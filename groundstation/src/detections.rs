use serde_json::{Value, json};
use std::io::{BufRead, BufReader};
use std::sync::{Arc, LazyLock, Mutex, MutexGuard, PoisonError};
use std::time::Duration;

use crate::router::Backend;

pub const DEPS: &[&str] = &[
    "video.cameraUrls",
    "settings.appSettings.detectionsHttpPort.rawValue",
    "video.activeVideoSource",
    LATENCY_SETTING,
];
const LATENCY_SETTING: &str = "settings.appSettings.detectionsLatencyMs.rawValue";
pub const DEFAULT_LATENCY_MS: u64 = 150;
pub const STALE_MS: u64 = 1000;
const RETRY: Duration = Duration::from_secs(1);
const CONNECT_TIMEOUT: Duration = Duration::from_secs(3);
const SILENCE_TIMEOUT: Duration = Duration::from_secs(60);
const MAX_EVENT_BYTES: usize = 1 << 20;
const DETECTOR_LOST: &str = "the drone's detector stopped answering";

fn follows() -> bool {
    cfg!(not(target_family = "wasm")) || crate::device::paired()
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Source {
    pub host: String,
    pub camera: String,
    pub port: Option<u16>,
}

impl Source {
    fn base(&self) -> String {
        let authority = self
            .port
            .map(|p| format!("{}:{p}", self.host))
            .unwrap_or_else(|| self.host.clone());
        format!("http://{authority}/api/v1/cameras/{}", self.camera)
    }

    pub fn stream_url(&self) -> String {
        format!("{}/detections/events", self.base())
    }

    pub fn track_url(&self) -> String {
        format!("{}/track", self.base())
    }

    pub fn pursue_url(&self) -> String {
        format!("{}/pursuit", self.base())
    }
}

#[derive(Debug, Clone)]
pub struct Frame {
    pub boxes: Vec<Value>,
    pub track: Value,
    pub pursuit: Value,
    pub received_ms: u64,
    pub captured_ms: u64,
    pub grounds: Vec<Seen>,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Seen {
    pub position: crate::dropsim::Point,
    pub target: bool,
}

const CAR_SIZED: [&str; 3] = ["car", "van", "truck"];

fn centre_of(found: &Value) -> Option<(f64, f64)> {
    let number = |key: &str| found[key].as_f64();
    Some((
        number("x")? + number("w")? / 2.0,
        number("y")? + number("h")? / 2.0,
    ))
}

fn car_sized(found: &Value) -> bool {
    found["target"] == true
        || CAR_SIZED.iter().any(|label| {
            found["label"]
                .as_str()
                .unwrap_or("")
                .eq_ignore_ascii_case(label)
        })
}

impl Frame {
    pub fn target_centre(&self) -> Option<(f64, f64)> {
        centre_of(self.boxes.iter().find(|b| b["target"] == true)?)
    }
}

pub fn grounded(
    frame: Frame,
    project: impl Fn((f64, f64)) -> Option<crate::dropsim::Point>,
) -> Frame {
    let grounds = frame
        .boxes
        .iter()
        .filter(|found| car_sized(found))
        .filter_map(|found| {
            centre_of(found).and_then(&project).map(|position| Seen {
                position,
                target: found["target"] == true,
            })
        })
        .collect();
    Frame { grounds, ..frame }
}

fn grounded_now(frame: Frame) -> Frame {
    let captured_ms = frame.captured_ms;
    grounded(frame, |centre| {
        crate::hub::lock()
            .active()
            .and_then(|vehicle| vehicle.object_at(centre, captured_ms))
    })
}

#[derive(Debug, Default)]
pub struct Feed {
    source: Option<Source>,
    latency_ms: Option<u64>,
    generation: u64,
    frame: Option<Frame>,
    error: Option<String>,
    heard: bool,
    stale_announced: bool,
}

pub static FEED: LazyLock<Mutex<Feed>> = LazyLock::new(|| Mutex::new(Feed::default()));
pub static ON_CHANGE: Mutex<Option<Arc<dyn Fn() + Send + Sync>>> = Mutex::new(None);

pub fn lock() -> MutexGuard<'static, Feed> {
    FEED.lock().unwrap_or_else(PoisonError::into_inner)
}

pub fn parse(url: &str, port: Option<u16>) -> Option<Source> {
    let parsed = url::Url::parse(url).ok()?;
    let host = parsed.host_str()?.to_string();
    let segments: Vec<&str> = parsed.path_segments()?.filter(|s| !s.is_empty()).collect();
    let camera = match segments.as_slice() {
        [] => return None,
        [.., before, last] if matches!(*last, "whep" | "whip") => before,
        [.., last] => last,
    };
    Some(Source {
        host,
        camera: camera.to_string(),
        port,
    })
}

fn caption(b: &Value) -> String {
    let label = b.get("label").and_then(Value::as_str).unwrap_or("");
    let percent = (b
        .get("conf")
        .and_then(Value::as_f64)
        .filter(|s| s.is_finite())
        .unwrap_or(0.0)
        * 100.0) as i64;
    match b.get("target").and_then(Value::as_bool) == Some(true) {
        false => String::new(),
        true => match (label.is_empty(), percent <= 0) {
            (true, true) => String::new(),
            (true, false) => format!("{percent}%"),
            (false, true) => label.to_string(),
            (false, false) => format!("{label} {percent}%"),
        },
    }
}

pub fn frame_from(payload: &Value, received_ms: u64, assumed_latency_ms: u64) -> Frame {
    let latency_ms = payload
        .get("ageMs")
        .and_then(Value::as_f64)
        .filter(|age| age.is_finite() && *age >= 0.0)
        .map_or(assumed_latency_ms, |age| age as u64);
    let boxes = payload
        .get("boxes")
        .and_then(Value::as_array)
        .map(|boxes| {
            boxes
                .iter()
                .map(|b| {
                    json!({
                        "x": b.get("x").and_then(Value::as_f64).unwrap_or(0.0),
                        "y": b.get("y").and_then(Value::as_f64).unwrap_or(0.0),
                        "w": b.get("w").and_then(Value::as_f64).unwrap_or(0.0),
                        "h": b.get("h").and_then(Value::as_f64).unwrap_or(0.0),
                        "label": b.get("label").and_then(Value::as_str).unwrap_or(""),
                        "confidence": b.get("conf").and_then(Value::as_f64).filter(|score| score.is_finite()),
                        "target": b.get("target").and_then(Value::as_bool).unwrap_or(false),
                        "caption": caption(b),
                    })
                })
                .collect()
        })
        .unwrap_or_default();
    Frame {
        boxes,
        track: payload.get("track").cloned().unwrap_or(Value::Null),
        pursuit: payload.get("pursuit").cloned().unwrap_or(Value::Null),
        received_ms,
        captured_ms: received_ms.saturating_sub(latency_ms),
        grounds: Vec::new(),
    }
}

pub fn event_payload(line: &str) -> Option<Value> {
    line.strip_prefix("data:")
        .and_then(|data| serde_json::from_str(data.trim()).ok())
}

impl Feed {
    pub fn latency(&self) -> u64 {
        self.latency_ms.unwrap_or(DEFAULT_LATENCY_MS)
    }

    pub fn retarget(&mut self, source: Option<Source>) -> bool {
        if self.source == source {
            return false;
        }
        self.source = source;
        self.generation += 1;
        self.frame = None;
        self.error = None;
        self.heard = false;
        self.stale_announced = false;
        true
    }

    pub fn receive(&mut self, generation: u64, frame: Frame) -> bool {
        if generation != self.generation {
            return false;
        }
        self.frame = Some(frame);
        self.error = None;
        self.heard = true;
        self.stale_announced = false;
        true
    }

    pub fn went_stale(&mut self, now_ms: u64) -> bool {
        let stale = self
            .frame
            .as_ref()
            .is_some_and(|f| now_ms.saturating_sub(f.received_ms) > STALE_MS);
        let first = stale && !self.stale_announced;
        self.stale_announced = self.stale_announced || first;
        first
    }

    pub fn fail(&mut self, generation: u64, error: String) -> bool {
        if generation != self.generation {
            return false;
        }
        self.error = Some(error);
        true
    }

    pub fn fresh_boxes(&self, now_ms: u64) -> Option<(Vec<Value>, u64)> {
        self.frame
            .as_ref()
            .filter(|f| now_ms.saturating_sub(f.received_ms) <= STALE_MS)
            .map(|f| (f.boxes.clone(), f.received_ms))
    }

    pub fn target_width(&self, now_ms: u64) -> Option<f64> {
        self.fresh_boxes(now_ms)?
            .0
            .iter()
            .find(|found| found["target"] == true)?["w"]
            .as_f64()
    }

    pub fn grounds(&self, now_ms: u64) -> Option<(Vec<Seen>, u64)> {
        self.frame
            .as_ref()
            .filter(|f| now_ms.saturating_sub(f.received_ms) <= STALE_MS)
            .map(|f| (f.grounds.clone(), f.captured_ms))
    }

    pub fn tracker(&self, now_ms: u64) -> Option<(Source, Option<Value>)> {
        let frame = self
            .frame
            .as_ref()
            .filter(|f| now_ms.saturating_sub(f.received_ms) <= STALE_MS)?;
        let target = frame
            .boxes
            .iter()
            .find(|b| b.get("target").and_then(Value::as_bool).unwrap_or(false))
            .map(|b| json!({ "x": b["x"], "y": b["y"], "width": b["w"], "height": b["h"] }));
        self.source.clone().map(|source| (source, target))
    }

    pub fn pursuit(&self, now_ms: u64) -> Value {
        self.frame
            .as_ref()
            .filter(|f| now_ms.saturating_sub(f.received_ms) <= STALE_MS)
            .map(|f| f.pursuit.clone())
            .unwrap_or(Value::Null)
    }

    pub fn snapshot(&self, now_ms: u64) -> Value {
        let age_ms = self
            .frame
            .as_ref()
            .map(|f| now_ms.saturating_sub(f.received_ms));
        let stale = age_ms.is_none_or(|age| age > STALE_MS);
        json!({
            "kind": "object",
            "class": "Detections",
            "available": self.source.is_some() && self.heard,
            "host": self.source.as_ref().map(|s| s.host.clone()),
            "camera": self.source.as_ref().map(|s| s.camera.clone()),
            "stale": stale,
            "ageMs": age_ms,
            "boxes": if stale { Vec::new() } else { self.frame.as_ref().map(|f| f.boxes.clone()).unwrap_or_default() },
            "track": if stale { Value::Null } else { self.frame.as_ref().map(|f| f.track.clone()).unwrap_or(Value::Null) },
            "pursuit": if stale { Value::Null } else { self.frame.as_ref().map(|f| f.pursuit.clone()).unwrap_or(Value::Null) },
            "error": self.error.as_ref().filter(|_| self.heard).map(|_| DETECTOR_LOST),
            "cause": self.error,
        })
    }
}

fn changed() {
    let hook = ON_CHANGE
        .lock()
        .unwrap_or_else(PoisonError::into_inner)
        .clone();
    if let Some(hook) = hook {
        hook();
    }
}

#[cfg(target_family = "wasm")]
fn follow(source: Source, generation: u64) {
    wasm_bindgen_futures::spawn_local(async move {
        while lock().generation == generation {
            let followed =
                crate::http::stream_lines(&source.stream_url(), MAX_EVENT_BYTES, |line| {
                    if let Some(payload) = event_payload(line) {
                        let latency_ms = lock().latency();
                        let frame = frame_from(&payload, crate::hub::now_ms(), latency_ms);
                        crate::flightrecord::detection(
                            &payload,
                            frame.received_ms,
                            frame.captured_ms,
                        );
                        let frame = grounded_now(frame);
                        if lock().receive(generation, frame) {
                            changed();
                        }
                    }
                    lock().generation == generation
                })
                .await;
            if let Err(error) = followed
                && lock().fail(generation, error)
            {
                changed();
            }
            crate::background::pause(RETRY).await;
        }
    });
}

#[cfg(not(target_family = "wasm"))]
fn follow(source: Source, generation: u64) {
    let agent: ureq::Agent = ureq::Agent::config_builder()
        .timeout_connect(Some(CONNECT_TIMEOUT))
        .timeout_recv_body(Some(SILENCE_TIMEOUT))
        .build()
        .into();
    while lock().generation == generation {
        let outcome: Result<usize, String> = agent
            .get(source.stream_url())
            .call()
            .map_err(|e| e.to_string())
            .map(|response| {
                BufReader::new(response.into_body().into_reader())
                    .lines()
                    .map_while(Result::ok)
                    .take_while(|_| lock().generation == generation)
                    .filter_map(|line| event_payload(&line))
                    .map(|payload| {
                        let latency_ms = lock().latency();
                        let frame = frame_from(&payload, crate::hub::now_ms(), latency_ms);
                        crate::flightrecord::detection(
                            &payload,
                            frame.received_ms,
                            frame.captured_ms,
                        );
                        let frame = grounded_now(frame);
                        if lock().receive(generation, frame) {
                            changed();
                        }
                    })
                    .count()
            });
        match outcome {
            Ok(frames) if frames > 0 => {}
            Ok(_) => std::thread::sleep(RETRY),
            Err(error) => {
                if lock().fail(generation, error) {
                    changed();
                }
                std::thread::sleep(RETRY);
            }
        }
    }
}

pub fn wanted_source(backend: &dyn Backend) -> Option<Source> {
    let port = crate::read::value_number(&backend.value(DEPS[1]))
        .filter(|p| *p > 0.0 && *p <= 65535.0)
        .map(|p| p as u16);
    let video = backend.value_fields("video", "activeVideoSource,cameraUrls");
    let active = crate::read::integer(&video, "activeVideoSource")
        .and_then(|index| usize::try_from(index).ok())
        .unwrap_or(0);
    let url = video
        .get("cameraUrls")
        .and_then(Value::as_array)
        .and_then(|urls| urls.get(active))
        .and_then(Value::as_str)
        .unwrap_or_default()
        .to_string();
    parse(&url, port).filter(|_| follows())
}

pub fn maintain(backend: &dyn Backend) {
    let source = wanted_source(backend);
    let latency_ms = crate::read::value_number(&backend.value(LATENCY_SETTING))
        .filter(|ms| ms.is_finite() && *ms >= 0.0)
        .map(|ms| ms as u64);
    let mut feed = lock();
    feed.latency_ms = latency_ms;
    if feed.retarget(source.clone())
        && let Some(source) = source
    {
        let generation = feed.generation;
        crate::background::spawn("groundstation-detections", move || {
            follow(source, generation)
        })
        .expect("detections thread");
    }
}

pub fn detections_view(backend: &dyn Backend, _args: &[String]) -> Value {
    maintain(backend);
    let mut view = lock().snapshot(crate::hub::now_ms());
    view["pursuit"] = crate::devicetrack::offered_by(backend, view["pursuit"].take());
    view
}

#[cfg(test)]
pub(crate) static TEST_FEED: Mutex<()> = Mutex::new(());

#[cfg(test)]
pub(crate) fn show(frame: Option<Frame>) {
    lock().frame = frame;
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Cameras {
        url: &'static str,
        port: f64,
    }

    impl Backend for Cameras {
        fn get(&self, path: &str) -> String {
            match path {
                p if p == DEPS[1] => json!({ "value": self.port }).to_string(),
                _ => "{}".to_string(),
            }
        }
        fn get_fields(&self, _path: &str, _fields: &str) -> String {
            json!({ "activeVideoSource": 1, "cameraUrls": ["rtsp://10.0.0.1:8554/a", self.url] })
                .to_string()
        }
        fn set(&self, _p: &str, _v: &str) -> String {
            String::new()
        }
        fn invoke(&self, _p: &str, _a: &str) -> String {
            String::new()
        }
        fn watch(&self, _p: &[String]) {}
    }

    #[test]
    fn the_feed_follows_the_active_camera_s_device_without_any_screen_asking() {
        assert_eq!(
            wanted_source(&Cameras {
                url: "rtsp://192.168.1.5:8554/cam1",
                port: 8099.0
            }),
            Some(Source {
                host: "192.168.1.5".to_string(),
                camera: "cam1".to_string(),
                port: Some(8099),
            })
        );
        assert_eq!(
            wanted_source(&Cameras { url: "", port: 0.0 }),
            None,
            "no camera URL, no feed"
        );
    }

    #[test]
    fn the_target_box_is_grounded_at_its_centre_at_the_object_s_half_height_while_fresh() {
        let spot = crate::dropsim::Point {
            lat: 47.0,
            lon: 8.0,
        };
        let frame = frame_from(
            &json!({ "boxes": [
                { "x": 0.1, "y": 0.1, "w": 0.1, "h": 0.1, "label": "person" },
                { "x": 0.4, "y": 0.3, "w": 0.2, "h": 0.1, "label": "car", "target": true },
            ] }),
            5_000,
            0,
        );
        let grounded = grounded(frame, |(x, y)| {
            ((x - 0.5).abs() < 1e-9 && (y - 0.35).abs() < 1e-9).then_some(spot)
        });
        let mut feed = Feed::default();
        assert!(feed.receive(0, grounded));
        assert_eq!(
            feed.grounds(5_400),
            Some((
                vec![Seen {
                    position: spot,
                    target: true
                }],
                5_000
            )),
            "every car-sized box's centre, projected and stamped with its frame time; the person is not a candidate"
        );
        assert_eq!(
            feed.grounds(5_000 + STALE_MS + 1),
            None,
            "a stale frame shows nothing"
        );

        let untargeted = frame_from(
            &json!({ "boxes": [{ "x": 0.1, "y": 0.1, "w": 0.1, "h": 0.1 }] }),
            6_000,
            0,
        );
        assert_eq!(
            untargeted.target_centre(),
            None,
            "boxes, but none marked as the target"
        );
    }

    #[test]
    fn the_rtsp_url_names_the_host_and_the_camera_as_the_qml_overlay_did() {
        let source = |host: &str, camera: &str| {
            Some(Source {
                host: host.into(),
                camera: camera.into(),
                port: None,
            })
        };
        assert_eq!(
            parse("rtsp://10.0.0.5:8554/front", None),
            source("10.0.0.5", "front")
        );
        assert_eq!(
            parse("rtsp://user:pw@drone.local:8554/cams/rear/whep?x=1", None),
            source("drone.local", "rear")
        );
        assert_eq!(
            parse("rtsp://drone.local/whep", None),
            source("drone.local", "whep")
        );
        assert_eq!(
            parse("rtsp://cam:pw@cam/whep", None),
            source("cam", "whep"),
            "the host text inside the credentials does not confuse the path"
        );
        assert_eq!(
            parse("rtsp://[::1]:8554/front", None),
            source("[::1]", "front")
        );
        assert_eq!(parse("rtsp://drone.local:8554/", None), None);
        assert_eq!(parse("not a url", None), None);
        assert!(parse("", None).is_none());
        assert_eq!(
            parse("rtsp://10.0.0.5:8554/front", None)
                .unwrap()
                .stream_url(),
            "http://10.0.0.5/api/v1/cameras/front/detections/events"
        );
        assert_eq!(
            parse("rtsp://10.0.0.5:8554/front", Some(8080))
                .unwrap()
                .stream_url(),
            "http://10.0.0.5:8080/api/v1/cameras/front/detections/events",
            "a rig can serve the stream on an unprivileged port"
        );
    }

    #[test]
    fn the_pursuit_state_rides_the_detections_payload_to_the_heads() {
        let mut feed = Feed::default();
        let generation = feed.generation;
        let payload = event_payload(
            r#"data: {"boxes":[],"ageMs":0,"pursuit":{"engaged":true,"ready":true,"reason":""}}"#,
        )
        .unwrap();
        assert!(feed.receive(generation, frame_from(&payload, 1_000, 0)));
        assert_eq!(
            feed.pursuit(1_100),
            json!({ "engaged": true, "ready": true, "reason": "" }),
            "the pursuit object from aircastd reaches the heads via the feed"
        );
        assert_eq!(
            feed.snapshot(1_100)["pursuit"],
            json!({ "engaged": true, "ready": true, "reason": "" })
        );
        assert_eq!(
            feed.pursuit(1_000 + STALE_MS + 1),
            Value::Null,
            "a stale feed reports no pursuit"
        );
    }

    #[test]
    fn a_box_the_detector_put_no_score_on_says_so_rather_than_saying_zero() {
        let mut feed = Feed::default();
        let generation = feed.generation;
        let unscored = event_payload(
            r#"data: {"boxes":[{"label":"car","x":0.1,"y":0.2,"w":0.3,"h":0.4}],"ageMs":0}"#,
        )
        .unwrap();
        assert!(feed.receive(generation, frame_from(&unscored, 1_000, 0)));
        assert_eq!(
            feed.snapshot(1_100)["boxes"][0]["confidence"],
            Value::Null,
            "this was served as 0.0, which draws \"car 0%\" and asserts the detector reported no confidence - a measurement it never made, and a low-confidence box then looks exactly like an unscored one"
        );
    }

    #[test]
    fn frames_arrive_as_sse_lines_and_go_stale_after_a_second() {
        let mut feed = Feed::default();
        assert_eq!(feed.snapshot(0)["available"], false);
        assert!(feed.retarget(parse("rtsp://h:8554/cam", None)));
        assert!(
            !feed.retarget(parse("rtsp://h:8554/cam", None)),
            "the same source does not restart the stream"
        );
        assert!(
            feed.retarget(parse("rtsp://h:8554/cam", Some(8080))),
            "a changed port is a new source"
        );
        let generation = feed.generation;
        let payload = event_payload(r#"data: {"boxes":[{"label":"car","conf":0.91,"x":0.1,"y":0.2,"w":0.3,"h":0.4,"target":true}],"ageMs":0}"#).unwrap();
        assert!(event_payload(": keepalive").is_none());
        assert!(feed.receive(generation, frame_from(&payload, 5_000, 0)));
        let fresh = feed.snapshot(5_500);
        assert_eq!(fresh["stale"], false);
        assert_eq!(fresh["ageMs"], 500);
        assert_eq!(
            fresh["boxes"][0],
            json!({ "x": 0.1, "y": 0.2, "w": 0.3, "h": 0.4, "label": "car", "confidence": 0.91, "target": true, "caption": "car 91%" })
        );

        assert!(!feed.went_stale(5_500));
        let old = feed.snapshot(6_001);
        assert_eq!(
            (old["stale"].clone(), old["boxes"].as_array().unwrap().len()),
            (json!(true), 0)
        );
        assert!(
            feed.went_stale(6_001),
            "the first tick past a second announces the blank"
        );
        assert!(!feed.went_stale(6_100), "and only the first");
        assert!(
            !feed.receive(generation - 1, frame_from(&payload, 7_000, 0)),
            "a frame from a superseded stream is dropped"
        );
        assert!(feed.fail(generation, "connection refused".into()));
        let lost = feed.snapshot(7_000);
        assert_eq!(
            (lost["error"].clone(), lost["cause"].clone()),
            (json!(DETECTOR_LOST), json!("connection refused")),
            "a detector that went quiet is told in plain words, the socket error kept for logs"
        );
        assert!(feed.retarget(None));
        assert_eq!(
            feed.snapshot(7_000),
            json!({ "kind": "object", "class": "Detections", "available": false, "host": null, "camera": null, "stale": true, "ageMs": null, "boxes": [], "track": null, "pursuit": null, "error": null, "cause": null })
        );
    }

    #[test]
    fn a_camera_whose_host_has_no_detector_shows_no_detections_and_no_error() {
        let mut feed = Feed::default();
        assert!(feed.retarget(parse("rtsp://192.168.105.1:18554/e2e", None)));
        let generation = feed.generation;
        assert!(feed.fail(generation, "io: Connection refused".into()));
        let quiet = feed.snapshot(1_000);
        assert_eq!(
            (
                quiet["available"].clone(),
                quiet["error"].clone(),
                quiet["cause"].clone()
            ),
            (json!(false), json!(null), json!("io: Connection refused")),
            "a plain RTSP camera never had a detector, so there is nothing to warn about"
        );
    }
}
