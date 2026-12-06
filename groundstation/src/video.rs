use serde_json::{Value, json};

use crate::read::{flag, integer, text};
use crate::router::Backend;

pub const VIDEO_DEPS: &[&str] = &[
    "video.isStreamSource",
    "video.hasMultipleVideoSources",
    "video.hasVideo",
    "video.decoding",
    "video.streaming",
    "video.recording",
    "video.activeVideoSource",
    "video.videoSize",
    "video.cameraStatuses",
    "video.cameraConnecting",
    "video.cameraRecording",
    "video.cameraConfigured",
    "video.cameraFromDrone",
    "video.cameraNames",
    "video.cameraSources",
    "video.cameraUrls",
    "settings.videoSettings.cameras",
    "settings.videoSettings.streamEnabled",
    "vehicle.fightMode",
];

fn fight_mode(backend: &dyn Backend) -> bool {
    flag(&backend.value_fields("vehicle", "fightMode"), "fightMode")
}

pub fn no_video_text(source: &str, url: &str) -> String {
    match () {
        _ if source.contains("UDP") || source.contains("MPEG-TS") => format!(
            "No video on UDP port {}",
            url.rsplit(':').next().unwrap_or(url)
        ),
        _ if url.is_empty() => format!("No video from {source}"),
        _ => format!("No video from {url}"),
    }
}
const STAND_IN: &str = "showing synthetic view";

pub fn stand_in_text(
    source: &str,
    title: &str,
    decoding: bool,
    connecting: bool,
) -> Option<String> {
    match (
        source.is_empty() || source == crate::videostate::SOURCE_SYNTHETIC || decoding,
        connecting,
    ) {
        (true, _) => None,
        (false, true) => Some(format!("Connecting to {title} · {STAND_IN}")),
        (false, false) => Some(format!("No video from {title} · {STAND_IN}")),
    }
}

pub const CAMERA_FIELDS: &str = "modelName,vendor,cameraMode,capturePhotosState,captureVideoState,recordTimeStr,storageStatus,storageFreeStr,capturesPhotos,capturesVideo,hasVideoStream,hasModes,photosInVideoMode,videoInPhotoMode,photoCaptureMode,photoLapse,photoLapseCount,batteryRemaining,hasZoom,zoomLevel,hasTracking,thermalMode,thermalOpacity,thermalStreamInstance,trackingEnabled,trackingImageIsActive,trackingImageRect,trackingImagePoint,trackingImageRadius,supportsTrackingRect,supportsTrackingPoint,streamLabels,currentStream";
pub const CAMERA_DEPS: &[&str] = &[
    "vehicles.activeVehicleAvailable",
    "vehicle.cameraManager.cameraLabels",
    "vehicle.cameraManager.currentCameraInstance.modelName",
    "vehicle.cameraManager.currentCameraInstance.vendor",
    "vehicle.cameraManager.currentCameraInstance.cameraMode",
    "vehicle.cameraManager.currentCameraInstance.capturePhotosState",
    "vehicle.cameraManager.currentCameraInstance.captureVideoState",
    "vehicle.cameraManager.currentCameraInstance.recordTimeStr",
    "vehicle.cameraManager.currentCameraInstance.storageStatus",
    "vehicle.cameraManager.currentCameraInstance.storageFreeStr",
    "vehicle.cameraManager.currentCameraInstance.capturesPhotos",
    "vehicle.cameraManager.currentCameraInstance.photosInVideoMode",
    "vehicle.cameraManager.currentCameraInstance.photoCaptureMode",
    "vehicle.cameraManager.currentCameraInstance.photoLapse",
    "vehicle.cameraManager.currentCameraInstance.photoLapseCount",
    "vehicle.cameraManager.currentCameraInstance.videoInPhotoMode",
    "vehicle.cameraManager.currentCameraInstance.capturesVideo",
    "vehicle.cameraManager.currentCameraInstance.hasVideoStream",
    "vehicle.cameraManager.currentCameraInstance.hasModes",
    "vehicle.cameraManager.currentCameraInstance.batteryRemaining",
    "vehicle.cameraManager.currentCameraInstance.hasZoom",
    "vehicle.cameraManager.currentCameraInstance.zoomLevel",
    "vehicle.cameraManager.currentCameraInstance.trackingEnabled",
    "vehicle.cameraManager.currentCameraInstance.trackingImageIsActive",
    "vehicle.cameraManager.currentCameraInstance.trackingImageRect",
    "vehicle.cameraManager.currentCameraInstance.trackingImagePoint",
    "vehicle.cameraManager.currentCameraInstance.trackingImageRadius",
    "vehicle.cameraManager.currentCameraInstance.thermalMode",
    "vehicle.cameraManager.currentCameraInstance.streamLabels",
    "vehicle.cameraManager.currentCameraInstance.currentStream",
    "vehicle.cameraManager.currentCamera",
    "vehicle.cameraTriggerPoints.count",
    crate::devicetrack::TRACK_CHANGED,
    "vehicle.fightMode",
];

const UNDEFINED_MODE: i64 = -1;
const POINT_BOX_RADIUS: f64 = 0.04;

fn point_box(camera: &Value) -> Option<Value> {
    let point = camera.get("trackingImagePoint")?;
    let (x, y) = (point.get("x")?.as_f64()?, point.get("y")?.as_f64()?);
    let radius = camera
        .get("trackingImageRadius")
        .and_then(Value::as_f64)
        .filter(|r| *r > 0.0)
        .unwrap_or(POINT_BOX_RADIUS);
    let tall = radius * crate::gimbalgeo::IMAGE_ASPECT;
    Some(json!({ "x": x - radius, "y": y - tall, "width": 2.0 * radius, "height": 2.0 * tall }))
}
const PHOTO_CAPTURE_IDLE: i64 = 0;
const PHOTO_CAPTURE_IN_PROGRESS: i64 = 1;
const PHOTO_CAPTURE_INTERVAL_IDLE: i64 = 2;
const PHOTO_CAPTURE_INTERVAL_IN_PROGRESS: i64 = 3;
const STORAGE_NOT_SUPPORTED: i64 = 3;
const VIDEO_CAPTURE_STOPPED: i64 = 0;
const VIDEO_CAPTURE_RUNNING: i64 = 1;
const TIMELAPSE: i64 = 1;
const PHOTO_MODE: i64 = 0;
const VIDEO_MODE: i64 = 1;
const SURVEY_MODE: i64 = 2;
const IDLE_CLOCK: &str = "00:00:00";

pub fn video_summary(
    build_shows_video: bool,
    available: bool,
    decoding: bool,
    recording: bool,
    connecting: bool,
    configured: usize,
) -> &'static str {
    match (
        build_shows_video,
        available,
        decoding,
        recording,
        connecting,
        configured,
    ) {
        (false, ..) => "This build cannot show video.",
        (true, true, true, true, ..) => "Streaming and recording.",
        (true, true, true, false, ..) => "Streaming.",
        (true, true, false, _, true, _) => "Waiting for a stream.",
        (true, false, .., 0) => "No stream URL is set.",
        _ => "Not streaming.",
    }
}

fn shot_points(backend: &dyn Backend) -> Vec<Value> {
    backend.value("vehicle.cameraTriggerPoints")
        .get("elements")
        .and_then(Value::as_array)
        .map(|listed| {
            listed
                .iter()
                .filter_map(|point| {
                    let at = point.get("coordinate")?;
                    Some(json!({ "latitude": at.get("latitude")?.as_f64()?, "longitude": at.get("longitude")?.as_f64()? }))
                })
                .collect()
        })
        .unwrap_or_default()
}

pub fn video_view(backend: &dyn Backend, _args: &[String]) -> Value {
    let setting = |name: &str| {
        backend
            .value(&format!("settings.videoSettings.{name}"))
            .get("value")
            .cloned()
            .unwrap_or(Value::Null)
    };
    let video = backend.value_fields("video", "hasVideo,gstreamerEnabled,isStreamSource,decoding,streaming,recording,activeVideoSource,videoSize,hasMultipleVideoSources,cameraStatuses,cameraConnecting,cameraRecording,cameraConfigured,cameraFromDrone,cameraNames,cameraSources,cameraUrls");
    let strings = |key: &str| -> Vec<String> {
        video
            .get(key)
            .and_then(Value::as_array)
            .map(|a| {
                a.iter()
                    .map(|v| v.as_str().unwrap_or("").to_string())
                    .collect()
            })
            .unwrap_or_default()
    };
    let flags = |key: &str| -> Vec<bool> {
        video
            .get(key)
            .and_then(Value::as_array)
            .map(|a| a.iter().map(|v| v.as_bool().unwrap_or(false)).collect())
            .unwrap_or_default()
    };
    let (statuses, connecting, recording_flags) = (
        strings("cameraStatuses"),
        flags("cameraConnecting"),
        flags("cameraRecording"),
    );
    let (configured_flags, drone_flags, names, sources, urls) = (
        flags("cameraConfigured"),
        flags("cameraFromDrone"),
        strings("cameraNames"),
        strings("cameraSources"),
        strings("cameraUrls"),
    );
    let active = integer(&video, "activeVideoSource").unwrap_or(0);
    let at = |list: &Vec<String>| {
        usize::try_from(active)
            .ok()
            .and_then(|index| list.get(index).cloned())
            .unwrap_or_default()
    };
    let active_slot = usize::try_from(active).unwrap_or(0);
    let cameras: Vec<Value> = statuses
        .iter()
        .enumerate()
        .map(|(slot, status)| {
            json!({
                "slot": slot,
                "title": crate::cameras::title(names.get(slot).map_or("", String::as_str), slot),
                "status": status,
                "connecting": connecting.get(slot).copied().unwrap_or(false),
                "recording": recording_flags.get(slot).copied().unwrap_or(false),
                "enabled": true,
                "configured": configured_flags.get(slot).copied().unwrap_or(false),
                "fromDrone": drone_flags.get(slot).copied().unwrap_or(false),
            })
        })
        .collect();
    let available = flag(&video, "hasVideo");
    let decoding = flag(&video, "decoding");
    let source_size = video
        .get("videoSize")
        .filter(|_| decoding)
        .and_then(|size| Some((size.get("width")?.as_i64()?, size.get("height")?.as_i64()?)))
        .filter(|(w, h)| *w > 0 && *h > 0)
        .map(|(width, height)| json!({ "width": width, "height": height }));
    let recording = flag(&video, "recording");
    let any_connecting = connecting.iter().any(|flag| *flag);
    let configured = cameras.iter().filter(|c| c["configured"] == true).count();
    json!({
        "kind": "object",
        "class": "Video",
        "available": available,
        "gstreamer": flag(&video, "gstreamerEnabled"),
        "streamSource": flag(&video, "isStreamSource"),
        "decoding": decoding,
        "streaming": flag(&video, "streaming"),
        "recording": recording,
        "sourceSize": source_size,
        "activeSource": active,
        "multipleSources": flag(&video, "hasMultipleVideoSources"),
        "anyConnecting": any_connecting,
        "configuredCount": configured,
        "summary": video_summary(flag(&video, "gstreamerEnabled"), available, decoding, recording, any_connecting, configured),
        "streamEnabled": setting("streamEnabled").as_bool().unwrap_or(true),
        "sourceChosen": !statuses.is_empty(),
        "noVideoReason": crate::videohost::stream_problem_text(),
        "noVideoText": no_video_text(&at(&sources), &at(&urls)),
        "standIn": stand_in_text(&at(&sources), &crate::cameras::title(&at(&names), active_slot), decoding, connecting.get(active_slot).copied().unwrap_or(false)),
        "cameras": cameras,
        "nativePipeline": crate::videohost::native_pipeline(),
        "pipPipeline": crate::videohost::pip_pipeline(),
        "whepEndpoints": crate::videohost::whep_endpoints(),
        "hlsEndpoints": crate::videohost::hls_endpoints(),
        "streamUris": crate::videohost::stream_uris(),
        "whepRestarts": crate::videohost::whep_restarts(),
        "whepTokens": crate::videohost::whep_tokens(),
        "deviceCamera": crate::videohost::device_camera(),
        "nativeRecording": crate::videohost::native_recording(),
        "recordRefusal": fight_mode(backend).then_some(crate::hub::NOTHING_RECORDED),
    })
}

pub const VIDEO_PREVIEW_DEPS: &[&str] = &["video.previews"];
const VIDEO_PREVIEW_CONNECTING: &str = "Connecting\u{2026}";
const VIDEO_PREVIEW_UNAVAILABLE: &str = "Open the camera to watch it.";

pub fn video_preview_view(backend: &dyn Backend, args: &[String]) -> Value {
    let Some(uri) = args
        .first()
        .filter(|uri| crate::videohost::whep_endpoint(uri).is_some())
    else {
        return json!({ "kind": "refused", "reason": "view.videoPreview takes a WHEP address, as view.videoPreview(http://falcon.local:8889/whep/front)" });
    };
    let held = backend
        .value("video.previews")
        .get("value")
        .and_then(Value::as_array)
        .cloned()
        .unwrap_or_default();
    let slot = held.iter().position(|shown| text(shown, "uri") == *uri);
    let shown = slot.map_or(Value::Null, |at| held[at].clone());
    let playing = flag(&shown, "decoding");
    let trying = slot.is_some() || held.iter().any(Value::is_null);
    let problem = text(&shown, "problem");
    json!({
        "kind": "object",
        "class": "VideoPreview",
        "channel": slot.map(|at| at + crate::videohost::VIDEO_CHANNELS),
        "playing": playing,
        "trying": trying,
        "text": match () {
            _ if playing => String::new(),
            _ if !problem.is_empty() => problem,
            _ if trying => VIDEO_PREVIEW_CONNECTING.to_string(),
            _ => VIDEO_PREVIEW_UNAVAILABLE.to_string(),
        },
        "pipeline": shown.get("pipeline").cloned().unwrap_or(Value::Null),
    })
}

pub fn camera_present(camera: &Value) -> bool {
    camera.get("kind").and_then(Value::as_str) == Some("object")
        && !text(camera, "modelName").is_empty()
}

const THERMAL_BLEND: i64 = 1;

fn thermal_token(mode: Option<i64>) -> Option<&'static str> {
    match mode? {
        0 => Some("off"),
        1 => Some("blend"),
        2 => Some("full"),
        3 => Some("picInPic"),
        _ => None,
    }
}

fn tracking_shapes(camera: &Value) -> Vec<&'static str> {
    [
        ("supportsTrackingRect", "rectangle"),
        ("supportsTrackingPoint", "point"),
    ]
    .iter()
    .filter(|(property, _)| flag(camera, property))
    .map(|(_, name)| *name)
    .collect()
}

const DESTRUCTIVE_OFFERS: [(&str, &str, &str, &str, &str, bool); 2] = [
    (
        "resetSettings",
        "Reset Camera Defaults",
        "Reset",
        "Reset Camera to Factory Settings",
        "Confirm resetting all settings?",
        false,
    ),
    (
        "formatStorage",
        "Storage",
        "Format",
        "Format Camera Storage",
        "Confirm erasing all files?",
        true,
    ),
];

const CAPTURE_DISABLED: i64 = 0;
const CAPTURE_IDLE: i64 = 1;
const CAPTURE_VIDEO: i64 = 2;
const CAPTURE_SINGLE_PHOTO: i64 = 2;
const CAPTURE_MULTIPLE_PHOTOS: i64 = 3;
const STORAGE_READY: i64 = 2;

fn photo_count_text(shots: i64) -> String {
    format!("{:05}", shots.rem_euclid(100_000))
}

fn photo_video_panel(camera: &Value, present: bool, shots: i64, fight: bool) -> Value {
    let raw_video = integer(camera, "captureVideoState").unwrap_or(CAPTURE_DISABLED);
    let raw_photo = integer(camera, "capturePhotosState").unwrap_or(CAPTURE_DISABLED);
    let in_photo = matches!(
        integer(camera, "cameraMode"),
        Some(PHOTO_MODE | SURVEY_MODE)
    );
    let (has_modes, stream) = (flag(camera, "hasModes"), flag(camera, "hasVideoStream"));
    let video_shown = present
        && if has_modes {
            !in_photo
        } else {
            flag(camera, "capturesVideo")
        };
    let photo_shown = present
        && if has_modes {
            in_photo
        } else {
            stream || flag(camera, "capturesPhotos")
        };
    let battery = integer(camera, "batteryRemaining").unwrap_or(-1);
    json!({
        "visible": present && (flag(camera, "capturesVideo") || flag(camera, "capturesPhotos") || flag(camera, "hasTracking") || stream),
        "inPhotoMode": in_photo,
        "selectVideoEnabled": !in_photo || raw_photo == CAPTURE_IDLE,
        "selectPhotoEnabled": in_photo || raw_video == CAPTURE_IDLE,
        "bothShown": video_shown && photo_shown,
        "video": video_shown.then(|| json!({
            "enabled": raw_video != CAPTURE_DISABLED && (!fight || raw_video == CAPTURE_VIDEO),
            "capturing": raw_video == CAPTURE_VIDEO,
            "idle": raw_video == CAPTURE_IDLE,
            "clock": if raw_video == CAPTURE_IDLE { IDLE_CLOCK.to_string() } else { text(camera, "recordTimeStr") },
        })),
        "photo": photo_shown.then(|| json!({
            "enabled": raw_photo != CAPTURE_DISABLED && (!fight || raw_photo == CAPTURE_MULTIPLE_PHOTOS),
            "capturing": matches!(raw_photo, CAPTURE_SINGLE_PHOTO | CAPTURE_MULTIPLE_PHOTOS),
            "idle": raw_photo == CAPTURE_IDLE,
            "press": match raw_photo { CAPTURE_MULTIPLE_PHOTOS => Some("stop"), CAPTURE_IDLE if !fight => Some("take"), _ => None },
            "count": photo_count_text(shots),
            "counted": shots > 0,
        })),
        "freeText": match fight {
            true => Some(crate::hub::NOTHING_RECORDED.to_string()),
            false => (integer(camera, "storageStatus") == Some(STORAGE_READY)).then(|| format!("Free: {}", text(camera, "storageFreeStr"))),
        },
        "batteryText": (battery >= 0).then(|| format!("Battery: {battery} %")),
    })
}

fn destructive_offers(present: bool, reports_storage: bool, recording: bool) -> Value {
    DESTRUCTIVE_OFFERS
        .iter()
        .map(|(id, label, button, title, prompt, needs_storage)| {
            let shown = present && (!needs_storage || reports_storage);
            let busy = shown && *needs_storage && recording;
            json!({
                "id": id,
                "label": label,
                "button": button,
                "title": title,
                "prompt": prompt,
                "offer": match (shown, busy) { (false, _) => "hidden", (true, true) => "blocked", (true, false) => "ready" },
                "reason": match busy { true => "The camera is recording.", false => "" },
                "destructive": true,
            })
        })
        .collect::<Vec<Value>>()
        .into()
}

fn stream_labels(camera: &Value) -> Vec<String> {
    camera
        .get("streamLabels")
        .and_then(Value::as_array)
        .map(|labels| {
            labels
                .iter()
                .filter_map(Value::as_str)
                .map(str::to_string)
                .collect()
        })
        .unwrap_or_default()
}

pub fn camera_view(backend: &dyn Backend, _args: &[String]) -> Value {
    let manager = backend.value_fields("vehicle.cameraManager", "cameraLabels");
    let labels: Vec<&str> = manager
        .get("cameraLabels")
        .and_then(Value::as_array)
        .map(|names| names.iter().filter_map(Value::as_str).collect())
        .unwrap_or_default();
    let camera = backend.value_fields("vehicle.cameraManager.currentCameraInstance", CAMERA_FIELDS);
    let model = text(&camera, "modelName");
    let present = camera_present(&camera);
    let thermal_available = present
        && camera
            .get("thermalStreamInstance")
            .is_some_and(|stream| stream.is_object());
    let shots = integer(
        &backend.value_fields("vehicle.cameraTriggerPoints", "count"),
        "count",
    )
    .unwrap_or(0);
    let vendor = text(&camera, "vendor");
    let mode = integer(&camera, "cameraMode").unwrap_or(UNDEFINED_MODE);
    let photo_status = match integer(&camera, "capturePhotosState") {
        Some(2) => PHOTO_CAPTURE_IN_PROGRESS,
        Some(3) => PHOTO_CAPTURE_INTERVAL_IN_PROGRESS,
        _ => PHOTO_CAPTURE_IDLE,
    };
    let video_status = if integer(&camera, "captureVideoState") == Some(2) {
        VIDEO_CAPTURE_RUNNING
    } else {
        VIDEO_CAPTURE_STOPPED
    };
    let record_time = text(&camera, "recordTimeStr");
    let storage_status = integer(&camera, "storageStatus");
    let storage_free = text(&camera, "storageFreeStr");
    let (captures_photos, has_modes) = (flag(&camera, "capturesPhotos"), flag(&camera, "hasModes"));
    let battery = integer(&camera, "batteryRemaining").unwrap_or(-1);
    let is_recording = video_status == VIDEO_CAPTURE_RUNNING;
    let timelapse = integer(&camera, "photoCaptureMode") == Some(TIMELAPSE);
    let taking_photo = matches!(
        photo_status,
        PHOTO_CAPTURE_IN_PROGRESS | PHOTO_CAPTURE_INTERVAL_IN_PROGRESS
    );
    let fight = fight_mode(backend);
    json!({
        "kind": "object",
        "class": "CameraControl",
        "present": present,
        "title": if !model.is_empty() { model.clone() } else if vendor.is_empty() { "Camera".to_string() } else { vendor.clone() },
        "model": model,
        "labels": labels,
        "choices": labels.len(),
        "selected": crate::read::value_number(&backend.value("vehicle.cameraManager.currentCamera")).map(|n| n as i64),
        "vendor": vendor,
        "mode": mode,
        "modeKnown": mode != UNDEFINED_MODE,
        "modeText": match mode { PHOTO_MODE => "Photo", VIDEO_MODE => "Video", SURVEY_MODE => "Survey", _ => "Not set" },
        "isRecording": is_recording,
        "isTakingPhoto": taking_photo,
        "stateText": match (is_recording, taking_photo, record_time.is_empty()) {
            (true, _, true) => "Recording".to_string(),
            (true, _, false) => format!("Recording {record_time}"),
            (false, true, _) => "Taking a photo".to_string(),
            _ => "Idle".to_string(),
        },
        "clockText": if is_recording && !record_time.is_empty() { record_time.clone() } else { IDLE_CLOCK.to_string() },
        "storageStatus": storage_status,
        "reportsStorage": storage_status != Some(STORAGE_NOT_SUPPORTED),
        "storageText": match storage_status {
            Some(0) => "No card".to_string(),
            Some(1) => "Not formatted".to_string(),
            Some(2) => if storage_free.is_empty() { "Ready".to_string() } else { storage_free.clone() },
            Some(STORAGE_NOT_SUPPORTED) => "This camera does not report storage.".to_string(),
            _ => "Not reported".to_string(),
        },
        "shots": shots,
        "shotsText": if shots > 0 { shots.to_string() } else { "\u{2014}".to_string() },
        "shotPoints": shot_points(backend),
        "batteryRemaining": battery,
        "batteryText": if battery >= 0 { format!("{battery}%") } else { String::new() },
        "thermalAvailable": thermal_available,
        "streamLabels": stream_labels(&camera),
        "currentStream": integer(&camera, "currentStream").unwrap_or(0),
        "thermalMode": thermal_available.then(|| thermal_token(integer(&camera, "thermalMode"))).flatten(),
        "thermalOpacity": (thermal_available && integer(&camera, "thermalMode") == Some(THERMAL_BLEND))
            .then(|| camera.get("thermalOpacity").and_then(Value::as_f64))
            .flatten(),
        "tracking": crate::devicetrack::tracking(&camera).or_else(|| present.then(|| json!({
            "supported": flag(&camera, "hasTracking"),
            "requested": flag(&camera, "trackingEnabled"),
            "reported": flag(&camera, "trackingImageIsActive"),
            "shapes": tracking_shapes(&camera),
            "rect": flag(&camera, "trackingImageIsActive").then(|| camera.get("trackingImageRect").cloned().filter(|r| r.is_object()).or_else(|| point_box(&camera))).flatten(),
        }))),
        "pursuit": crate::devicetrack::offered(crate::devicetrack::pursuit_state(), &camera),
        "hasZoom": flag(&camera, "hasZoom"),
        "zoomLevel": camera.get("zoomLevel").and_then(Value::as_f64).unwrap_or(0.0),
        "canRecord": present && integer(&camera, "captureVideoState").is_some_and(|state| state != CAPTURE_DISABLED) && (!fight || is_recording),
        "canPhoto": present && captures_photos && photo_status == PHOTO_CAPTURE_IDLE && !fight,
        "fightMode": fight,
        "photoMode": match timelapse { true => "timelapse", false => "single" },
        "lapseSeconds": timelapse.then(|| camera.get("photoLapse").and_then(Value::as_f64)).flatten(),
        "lapseCount": timelapse.then(|| integer(&camera, "photoLapseCount")).flatten(),
        "lapseUnlimited": timelapse && integer(&camera, "photoLapseCount") == Some(0),
        "canStopPhoto": present && matches!(photo_status, PHOTO_CAPTURE_INTERVAL_IDLE | PHOTO_CAPTURE_INTERVAL_IN_PROGRESS),
        "capturesPhotos": present && captures_photos,
        "hasVideoStream": present && flag(&camera, "hasVideoStream"),
        "panel": photo_video_panel(&camera, present, shots, fight),
        "hasModes": has_modes,
        "canChangeMode": present && has_modes && match mode {
            PHOTO_MODE | SURVEY_MODE => integer(&camera, "capturePhotosState") == Some(CAPTURE_IDLE),
            _ => integer(&camera, "captureVideoState") == Some(CAPTURE_IDLE),
        },
        "destructiveActions": destructive_offers(present, storage_status != Some(STORAGE_NOT_SUPPORTED), is_recording),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn in_fight_mode_the_camera_offers_no_capture_but_still_stops_one() {
        let idle = json!({ "kind": "object", "modelName": "ZR30", "capturesVideo": true, "capturesPhotos": true, "hasModes": false, "captureVideoState": 1, "capturePhotosState": 1, "storageStatus": 2, "storageFreeStr": "12 GB" });
        let calm = camera_view(&Fake::new(json!({ "kind": "object" }), idle.clone()), &[]);
        assert_eq!(
            (calm["canRecord"].as_bool(), calm["canPhoto"].as_bool()),
            (Some(true), Some(true))
        );
        let fight = camera_view(
            &Fake::new(json!({ "kind": "object" }), idle.clone()).fighting(),
            &[],
        );
        assert_eq!(
            (fight["canRecord"].as_bool(), fight["canPhoto"].as_bool()),
            (Some(false), Some(false))
        );
        assert_eq!(fight["panel"]["video"]["enabled"].as_bool(), Some(false));
        assert_eq!(fight["panel"]["photo"]["enabled"].as_bool(), Some(false));
        assert_eq!(fight["panel"]["photo"]["press"], Value::Null);
        assert_eq!(
            fight["panel"]["freeText"].as_str(),
            Some(crate::hub::NOTHING_RECORDED)
        );
        let mut recording = idle;
        recording["captureVideoState"] = json!(2);
        let stopping = camera_view(
            &Fake::new(json!({ "kind": "object" }), recording).fighting(),
            &[],
        );
        assert_eq!(
            stopping["canRecord"].as_bool(),
            Some(true),
            "a recording left running can still be stopped"
        );
        assert_eq!(stopping["panel"]["video"]["enabled"].as_bool(), Some(true));
        assert_eq!(
            video_view(
                &Fake::new(json!({ "kind": "object" }), json!({ "kind": "object" })).fighting(),
                &[]
            )["recordRefusal"]
                .as_str(),
            Some(crate::hub::NOTHING_RECORDED)
        );
        assert_eq!(
            video_view(
                &Fake::new(json!({ "kind": "object" }), json!({ "kind": "object" })),
                &[]
            )["recordRefusal"],
            Value::Null
        );
    }

    #[test]
    fn the_synthetic_view_standing_in_for_a_camera_says_which_camera_has_no_video() {
        assert_eq!(
            stand_in_text("RTSP Video Stream", "SITL camera", false, false).as_deref(),
            Some("No video from SITL camera · showing synthetic view")
        );
        assert_eq!(
            stand_in_text("RTSP Video Stream", "SITL camera", false, true).as_deref(),
            Some("Connecting to SITL camera · showing synthetic view")
        );
        assert_eq!(
            stand_in_text("RTSP Video Stream", "SITL camera", true, false),
            None,
            "a playing camera needs no stand-in"
        );
        assert_eq!(
            stand_in_text(
                crate::videostate::SOURCE_SYNTHETIC,
                "Synthetic view",
                false,
                false
            ),
            None,
            "the synthetic view chosen as the camera is not standing in for anything"
        );
        assert_eq!(
            stand_in_text("", "Camera 1", false, false),
            None,
            "with no camera there is nothing to stand in for"
        );
    }
    #[test]
    fn no_video_names_the_port_or_url_the_source_listens_on() {
        assert_eq!(
            no_video_text("UDP h.264 Video Stream", "0.0.0.0:5600"),
            "No video on UDP port 5600"
        );
        assert_eq!(
            no_video_text("RTSP Video Stream", "rtsp://cam/live"),
            "No video from rtsp://cam/live"
        );
        assert_eq!(no_video_text("Herelink", ""), "No video from Herelink");
    }

    struct Fake {
        video: Value,
        camera: Value,
        fight: bool,
    }

    impl Fake {
        fn new(video: Value, camera: Value) -> Fake {
            Fake {
                video,
                camera,
                fight: false,
            }
        }

        fn fighting(self) -> Fake {
            Fake {
                fight: true,
                ..self
            }
        }
    }

    impl Backend for Fake {
        fn get(&self, path: &str) -> String {
            match path {
                "vehicle.cameraTriggerPoints" => json!({ "kind": "object", "elements": [
                    { "coordinate": { "latitude": 47.397, "longitude": 8.546, "valid": true } },
                    { "coordinate": { "latitude": 47.398, "longitude": 8.547, "valid": true } },
                ] }),
                _ => json!({ "kind": "null" }),
            }
            .to_string()
        }
        fn get_fields(&self, path: &str, _f: &str) -> String {
            match path {
                "video" => self.video.to_string(),
                "vehicle.cameraManager.currentCameraInstance" => self.camera.to_string(),
                "vehicle.cameraManager" => {
                    json!({ "kind": "object", "cameraLabels": ["Sony ILCE-7", "Thermal"] })
                        .to_string()
                }
                "vehicle" => json!({ "kind": "object", "fightMode": self.fight }).to_string(),
                _ => json!({ "kind": "object", "count": 42 }).to_string(),
            }
        }
        fn set(&self, _p: &str, _v: &str) -> String {
            String::new()
        }
        fn invoke(&self, _path: &str, _args: &str) -> String {
            String::new()
        }
        fn watch(&self, _p: &[String]) {}
    }

    #[test]
    fn a_camera_lists_its_streams_and_the_one_showing() {
        let view = camera_view(
            &Fake::new(
                json!({ "kind": "object" }),
                json!({ "kind": "object", "modelName": "ZR30", "streamLabels": ["Wide", "Narrow"], "currentStream": 1 }),
            ),
            &[],
        );
        assert_eq!(
            (view["streamLabels"].clone(), view["currentStream"].clone()),
            (json!(["Wide", "Narrow"]), json!(1))
        );
    }

    #[test]
    fn a_thermal_slider_is_withheld_unless_the_camera_is_actually_blending() {
        let cam = |extra: Value| {
            let mut c = json!({ "kind": "object", "modelName": "ZR30" });
            extra.as_object().unwrap().iter().for_each(|(k, v)| {
                c[k] = v.clone();
            });
            camera_view(&Fake::new(json!({ "kind": "object" }), c), &[])
        };

        let none = cam(json!({}));
        assert_eq!(
            (
                none["thermalAvailable"].clone(),
                none["thermalMode"].clone(),
                none["thermalOpacity"].clone()
            ),
            (json!(false), Value::Null, Value::Null),
            "PhotoVideoControl gates the whole control on thermalStreamInstance being non-null, so a camera with no thermal stream has no mode rather than mode off"
        );

        let blending = cam(
            json!({ "thermalStreamInstance": { "kind": "object" }, "thermalMode": 1, "thermalOpacity": 60.0 }),
        );
        assert_eq!(
            (
                blending["thermalMode"].clone(),
                blending["thermalOpacity"].clone()
            ),
            (json!("blend"), json!(60.0))
        );

        let full = cam(
            json!({ "thermalStreamInstance": { "kind": "object" }, "thermalMode": 2, "thermalOpacity": 60.0 }),
        );
        assert_eq!(full["thermalMode"], "full");
        assert_eq!(
            full["thermalOpacity"],
            Value::Null,
            "Qt shows the blend slider only when the mode IS blend, so serving the number in every mode invites a head to draw a live slider that changes nothing - the enforce-checklist shape"
        );

        assert_eq!(
            cam(json!({ "thermalStreamInstance": { "kind": "object" }, "thermalMode": 9 }))["thermalMode"],
            Value::Null,
            "an enumerator the core does not know is not silently the first one"
        );
    }

    const CONSTANT_OR_COVERED: [&str; 17] = [
        "supportsTrackingRect",
        "supportsTrackingPoint",
        "hasTracking",
        "modelName",
        "vendor",
        "recordTimeStr",
        "storageFreeStr",
        "photoCaptureMode",
        "photoLapse",
        "thermalOpacity",
        "thermalStreamInstance",
        "capturesPhotos",
        "photosInVideoMode",
        "cameraMode",
        "capturePhotosState",
        "captureVideoState",
        "storageStatus",
    ];

    #[test]
    fn every_camera_field_the_view_serves_is_watched_by_name() {
        let watched: Vec<&str> = CAMERA_DEPS
            .iter()
            .filter_map(|dep| dep.strip_prefix("vehicle.cameraManager.currentCameraInstance."))
            .collect();

        assert!(
            watched.contains(&"zoomLevel"),
            "the filter has to find the names it is about, or the check below passes by finding nothing"
        );

        let unwatched: Vec<&str> = CAMERA_FIELDS
            .split(',')
            .filter(|field| !watched.contains(field))
            .filter(|field| !CONSTANT_OR_COVERED.contains(field))
            .collect();

        assert!(
            unwatched.is_empty(),
            "these are read by camera_view and named in no dep, so they update today only because a dep on any path of the camera object subscribes to the whole object - the moment the bridge narrows a watch to the named property they go silent with nothing to say why. If one is CONSTANT in MavlinkCameraControl.h it cannot be a dep at all and belongs in CONSTANT_OR_COVERED with that reason, which is what trackingStatus turned out to be: {unwatched:?}"
        );
    }

    #[test]
    fn an_unreported_zoom_is_the_value_qgc_itself_would_hold() {
        let cam = |extra: Value| {
            let mut c = json!({ "kind": "object", "modelName": "ZR30" });
            extra.as_object().unwrap().iter().for_each(|(k, v)| {
                c[k] = v.clone();
            });
            camera_view(&Fake::new(json!({ "kind": "object" }), c), &[])
        };

        assert_eq!(
            cam(json!({ "hasZoom": true, "zoomLevel": 4.5 }))["zoomLevel"],
            json!(4.5)
        );
        assert_eq!(
            cam(json!({ "hasZoom": true }))["zoomLevel"],
            json!(0.0),
            "VehicleCameraControl.h:268 declares _zoomLevel = 0.0, so a camera that has never reported one reads zero in QGC; serving 1.0 invents a 1x the vehicle never claimed, and the Android head uses its own 0.0 as the zoom-out clamp floor"
        );
        assert_eq!(
            cam(json!({}))["zoomLevel"],
            json!(0.0),
            "a camera with no zoom at all is not sitting at 1x either"
        );
    }

    #[test]
    fn the_two_camera_actions_that_cannot_be_undone_are_offered_the_way_qgc_offers_them() {
        let offers = |camera: Value| {
            camera_view(&Fake::new(json!({ "kind": "object" }), camera), &[])["destructiveActions"]
                .as_array()
                .unwrap()
                .iter()
                .map(|a| {
                    (
                        a["id"].as_str().unwrap().to_string(),
                        a["offer"].as_str().unwrap().to_string(),
                        a["destructive"].as_bool().unwrap(),
                    )
                })
                .collect::<Vec<(String, String, bool)>>()
        };

        let reporting =
            offers(json!({ "kind": "object", "modelName": "ZR30", "storageStatus": 2 }));
        assert_eq!(
            reporting,
            vec![
                ("resetSettings".to_string(), "ready".to_string(), true),
                ("formatStorage".to_string(), "ready".to_string(), true)
            ],
            "PhotoVideoControl.qml draws both buttons for a camera that reports storage, Reset row above Storage, and both open a confirmation because both are irreversible"
        );
        let rows = camera_view(
            &Fake::new(
                json!({ "kind": "object" }),
                json!({ "kind": "object", "modelName": "ZR30", "storageStatus": 2 }),
            ),
            &[],
        )["destructiveActions"]
            .clone();
        assert_eq!(
            [&rows[0], &rows[1]].map(|a| (
                a["label"].clone(),
                a["button"].clone(),
                a["title"].clone()
            )),
            [
                (
                    json!("Reset Camera Defaults"),
                    json!("Reset"),
                    json!("Reset Camera to Factory Settings")
                ),
                (
                    json!("Storage"),
                    json!("Format"),
                    json!("Format Camera Storage")
                ),
            ],
            "PhotoVideoControl.qml settings dialog labels each row, names the button, and titles the MessageDialog separately"
        );

        let no_storage =
            offers(json!({ "kind": "object", "modelName": "ZR30", "storageStatus": 3 }));
        assert_eq!(
            no_storage.iter().map(|o| o.1.as_str()).collect::<Vec<_>>(),
            vec!["ready", "hidden"],
            "PhotoVideoControl.qml:582 gates only Format on _cameraStorageSupported; Reset has no such gate, so hiding both would withhold a control QGC offers"
        );

        assert_eq!(
            offers(json!({ "kind": "null" }))
                .iter()
                .map(|o| o.1.as_str())
                .collect::<Vec<_>>(),
            vec!["hidden", "hidden"],
            "there is nothing to format or reset without a camera"
        );

        let recording = camera_view(&Fake::new(json!({ "kind": "object" }), json!({ "kind": "object", "modelName": "ZR30", "storageStatus": 2, "captureVideoState": 2 })), &[])["destructiveActions"].clone();
        assert_eq!(
            (
                recording[1]["offer"].clone(),
                recording[1]["reason"].clone()
            ),
            (json!("blocked"), json!("The camera is recording.")),
            "cameraproto.rs:713 refuses FormatStorage with Refusal::Busy while recording, so offering it as ready is a success that never happens - the view has to tell the truth about a gate the core already enforces"
        );
        assert_eq!(
            recording[0]["offer"], "ready",
            "ResetSettings is gated on nothing in either the QML or the protocol, so a recording camera can still be reset"
        );
    }

    #[test]
    fn a_point_lock_is_drawn_as_a_box_around_the_point() {
        let tracked = camera_view(
            &Fake::new(
                json!({ "kind": "object" }),
                json!({ "kind": "object", "modelName": "MOCKCAM", "hasTracking": true, "supportsTrackingPoint": true, "trackingEnabled": true, "trackingImageIsActive": true, "trackingImageRect": null, "trackingImagePoint": { "x": 0.5, "y": 0.4 }, "trackingImageRadius": 0.05 }),
            ),
            &[],
        );
        let rect = &tracked["tracking"]["rect"];
        let number = |key: &str| rect[key].as_f64().unwrap();
        assert!(
            (number("x") + number("width") / 2.0 - 0.5).abs() < 1e-9
                && (number("y") + number("height") / 2.0 - 0.4).abs() < 1e-9
                && (number("width") - 0.1).abs() < 1e-9,
            "a tap lock reports a point and radius, not a rectangle, and still needs a box on the picture: {rect}"
        );
    }

    #[test]
    fn a_tracking_rectangle_is_offered_only_while_the_camera_is_tracking() {
        let _feed = crate::detections::TEST_FEED
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner);
        let cam = |extra: Value| {
            let mut c = json!({ "kind": "object", "modelName": "ZR30" });
            extra.as_object().unwrap().iter().for_each(|(k, v)| {
                c[k] = v.clone();
            });
            camera_view(&Fake::new(json!({ "kind": "object" }), c), &[])
        };
        let rect = json!({ "x": 0.1, "y": 0.2, "width": 0.3, "height": 0.4 });

        let idle = cam(
            json!({ "hasTracking": true, "supportsTrackingRect": true, "supportsTrackingPoint": false, "trackingEnabled": false, "trackingImageIsActive": false, "trackingImageRect": rect }),
        );
        assert_eq!(
            (
                idle["tracking"]["supported"].clone(),
                idle["tracking"]["requested"].clone(),
                idle["tracking"]["reported"].clone()
            ),
            (json!(true), json!(false), json!(false)),
            "requested is QGC's record that it asked for the track and reported is the camera saying it is tracking; they were enabled and active, two near-synonyms for opposite sides of one question, and a reader given only the artifact could not tell which was which"
        );
        assert_eq!(
            idle["tracking"]["shapes"],
            json!(["rectangle"]),
            "the camera says which gestures it accepts, so a head offering a drag on a point-only camera is offering a command it will refuse. These were bits of a trackingStatus property the camera interface has not had since the upstream merge, so in the running app shapes was empty for every camera and no head offered tracking at all"
        );
        assert_eq!(
            idle["tracking"]["rect"],
            Value::Null,
            "the rectangle is whatever was last tracked, and trackingImageStatus is the only thing saying it is current - drawing a stale box over live video is a claim about where the target is now"
        );

        let live = cam(
            json!({ "hasTracking": true, "supportsTrackingRect": true, "supportsTrackingPoint": true, "trackingEnabled": true, "trackingImageIsActive": true, "trackingImageRect": rect }),
        );
        assert_eq!(
            live["tracking"]["rect"], rect,
            "and a QRectF only reaches a head at all because variantJson gained a case for it"
        );
        assert_eq!(live["tracking"]["shapes"], json!(["rectangle", "point"]));

        assert_eq!(
            cam(json!({}))["tracking"]["supported"],
            false,
            "a camera that does not report tracking supports none of it"
        );
    }

    #[test]
    fn the_video_summary_follows_the_stream_state() {
        assert_eq!(
            video_summary(false, false, false, false, false, 0),
            "This build cannot show video."
        );
        assert_eq!(
            video_summary(true, true, true, true, false, 1),
            "Streaming and recording."
        );
        assert_eq!(
            video_summary(true, true, true, false, false, 1),
            "Streaming."
        );
        assert_eq!(
            video_summary(true, true, false, false, true, 1),
            "Waiting for a stream."
        );
        assert_eq!(
            "No stream URL is set.",
            video_summary(true, false, false, false, false, 0),
            "hasVideo is streamEnabled && streamConfigured - both settings - so an operator who has \
             picked no source has to be told to pick one, not that their build cannot do video"
        );
        assert_eq!(
            video_summary(true, false, false, false, false, 2),
            "Not streaming."
        );
        assert_eq!(
            "This build cannot show video.",
            video_summary(false, true, true, false, false, 1),
            "only the build flag may claim a build limitation, whatever the stream is doing"
        );
        let three = Fake::new(
            json!({ "kind": "object", "gstreamerEnabled": true, "hasVideo": true, "decoding": false, "videoSize": { "width": 640, "height": 480 }, "activeVideoSource": 2, "cameraStatuses": ["Connecting", "Waiting", "Waiting"], "cameraConnecting": [true, false, false], "cameraRecording": [], "cameraConfigured": [true, false, false], "cameraFromDrone": [false, false, true], "cameraNames": ["Nose", "", "SIYI A8"], "cameraSources": ["RTSP Video Stream", "RTSP Video Stream", "UDP h.264 Video Stream"], "cameraUrls": ["rtsp://a/nose", "", "0.0.0.0:5600"] }),
            json!({ "kind": "null" }),
        );
        let view = video_view(&three, &[]);
        assert_eq!(
            view["sourceSize"],
            Value::Null,
            "a size only counts while a frame is decoding"
        );
        let decoding = video_view(
            &Fake::new(
                json!({ "kind": "object", "gstreamerEnabled": true, "hasVideo": true, "decoding": true, "videoSize": { "width": 640, "height": 480 }, "cameraStatuses": [], "cameraConnecting": [], "cameraRecording": [] }),
                json!({ "kind": "null" }),
            ),
            &[],
        );
        assert_eq!(
            decoding["sourceSize"],
            json!({ "width": 640, "height": 480 })
        );
        assert_eq!(view["cameras"][0]["configured"], true);
        assert_eq!(
            view["cameras"][1]["configured"], false,
            "a camera with no address is not configured"
        );
        assert_eq!(
            (
                view["cameras"][0]["title"].clone(),
                view["cameras"][1]["title"].clone()
            ),
            (json!("Nose"), json!("Camera 2")),
            "an unnamed camera is named by its place in the list"
        );
        assert_eq!(
            view["cameras"][2]["fromDrone"], true,
            "a camera the drone announced is marked so the operator knows where it came from"
        );
        assert_eq!(
            view["noVideoText"], "No video on UDP port 5600",
            "the no-video sentence describes the camera on screen, whichever it is"
        );
        assert_eq!(
            view["standIn"], "No video from SIYI A8 · showing synthetic view",
            "when the 3D view stands in for a camera, the pilot is told which camera is down"
        );
        assert_eq!(view["sourceChosen"], true);
        assert_eq!(view["configuredCount"], 1);
        assert_eq!(view["summary"], "Waiting for a stream.");
    }

    #[test]
    fn a_shutter_is_offered_on_the_terms_the_camera_control_actually_refuses_on() {
        let cam = |extra: Value| {
            let mut base = json!({ "kind": "object", "modelName": "ZR30", "capturesPhotos": true, "capturesVideo": true, "hasModes": true });
            extra.as_object().unwrap().iter().for_each(|(k, v)| {
                base[k] = v.clone();
            });
            camera_view(&Fake::new(json!({ "kind": "null" }), base), &[])
        };

        assert_eq!(
            cam(json!({ "cameraMode": 1 }))["canPhoto"],
            true,
            "in video mode a camera that cannot shoot stills there falls back to grabbing a video frame, as VehicleCameraControl::takePhoto does"
        );
        assert_eq!(
            cam(json!({ "cameraMode": 1, "photosInVideoMode": true }))["canPhoto"],
            true,
            "VehicleCameraControl.cc only refuses on the mode when photosInVideoMode is false; without that term the core greys out a shutter that works"
        );
        assert_eq!(
            cam(json!({ "cameraMode": 0, "capturePhotosState": 2 }))["canPhoto"],
            false,
            "takePhoto returns false when the status is not idle, so serving canPhoto here gives a head a live button whose tap does nothing and says nothing"
        );
        assert_eq!(cam(json!({ "cameraMode": 0 }))["canPhoto"], true);

        let silent = cam(json!({ "cameraMode": 0 }));
        assert_eq!(
            silent["storageStatus"],
            Value::Null,
            "STORAGE_STATUS_NOT_SUPPORTED is 3 and asserts the camera does not track storage, so defaulting silence to it makes a claim about hardware the core has heard nothing from"
        );
        assert_eq!(
            silent["reportsStorage"], true,
            "a camera that has not answered has not said it cannot answer, and PhotoVideoControl.qml hides the whole storage row on the value this used to default to"
        );
        assert_eq!(silent["storageText"], "Not reported");

        let unsupported = cam(json!({ "cameraMode": 0, "storageStatus": 3 }));
        assert_eq!(unsupported["reportsStorage"], false);
        assert_eq!(
            unsupported["storageText"], "This camera does not report storage.",
            "this camera DID report - it reported that storage is not a thing it tracks, which is not silence"
        );
        assert_ne!(unsupported["storageText"], silent["storageText"]);

        let ready = cam(json!({ "cameraMode": 0, "storageStatus": 2, "storageFreeStr": "12 GB" }));
        assert_eq!(ready["storageText"], "12 GB");
        assert_eq!(ready["reportsStorage"], true);
        assert_eq!(
            cam(json!({ "cameraMode": 0, "storageStatus": 0 }))["storageText"],
            "No card"
        );

        let configured = cam(
            json!({ "cameraMode": 0, "photoCaptureMode": 0, "photoLapse": 5.0, "photoLapseCount": 10 }),
        );
        assert_eq!(configured["photoMode"], "single");
        assert_eq!(
            configured["lapseCount"],
            Value::Null,
            "photoLapseCount keeps its last configured value in single mode, so serving it ungated tells a head this press takes ten shots when it takes one"
        );
        assert_eq!(configured["lapseSeconds"], Value::Null);
        assert_eq!(configured["lapseUnlimited"], false);

        let lapsing = cam(
            json!({ "cameraMode": 0, "photoCaptureMode": 1, "photoLapse": 5.0, "photoLapseCount": 0 }),
        );
        assert_eq!(lapsing["photoMode"], "timelapse");
        assert_eq!(lapsing["lapseCount"], 0);
        assert_eq!(
            lapsing["lapseUnlimited"], true,
            "zero is MAV_CMD_IMAGE_START_CAPTURE's unlimited, so a head rendering the number alone says none when it means forever"
        );
        assert_eq!(
            lapsing["canStopPhoto"], false,
            "configured for a timelapse is not the same as running one; the stop control appears when the status says an interval is under way"
        );
        assert_eq!(
            cam(json!({ "cameraMode": 0, "capturePhotosState": 3 }))["canStopPhoto"],
            true
        );
        assert_eq!(
            cam(json!({ "cameraMode": 0, "capturePhotosState": 2 }))["canStopPhoto"],
            false,
            "a single shot in progress is not an interval and stopTakePhoto refuses it"
        );

        assert_eq!(
            cam(json!({ "cameraMode": 0, "captureVideoState": 0, "videoInPhotoMode": true }))["canRecord"],
            false,
            "the record button follows captureVideoState, which VehicleCameraControl reports Disabled in photo mode whatever videoInPhotoMode says"
        );
        assert_eq!(
            cam(json!({ "cameraMode": 1, "captureVideoState": 1 }))["canRecord"],
            true
        );
        assert_eq!(
            cam(json!({ "cameraMode": 1, "captureVideoState": 2 }))["canRecord"],
            true,
            "a running recording is not a refusal, because the toggle is what stops it - which is why record takes no busy term and photo does"
        );
    }

    #[test]
    fn the_panel_shows_the_buttons_photo_video_control_shows() {
        let panel = |camera: Value| {
            camera_view(
                &Fake::new(
                    json!({ "kind": "null" }),
                    json!({ "kind": "object", "modelName": "C1" })
                        .as_object()
                        .unwrap()
                        .clone()
                        .into_iter()
                        .chain(camera.as_object().unwrap().clone())
                        .collect::<serde_json::Map<_, _>>()
                        .into(),
                ),
                &[],
            )["panel"]
                .clone()
        };
        let modeless = panel(
            json!({ "hasModes": false, "capturesVideo": true, "capturesPhotos": true, "captureVideoState": 1, "capturePhotosState": 2, "storageStatus": 2, "storageFreeStr": "12.0 GB", "batteryRemaining": 80 }),
        );
        assert!(
            modeless["bothShown"].as_bool().unwrap(),
            "a camera without modes offers record and photo side by side"
        );
        assert_eq!(
            (
                modeless["video"]["clock"].as_str(),
                modeless["video"]["enabled"].as_bool()
            ),
            (Some("00:00:00"), Some(true))
        );
        assert_eq!(
            (
                modeless["photo"]["capturing"].as_bool(),
                modeless["photo"]["press"].clone(),
                modeless["photo"]["count"].as_str()
            ),
            (Some(true), Value::Null, Some("00042")),
            "a single shot in progress keeps the button, drawn capturing, and a press does nothing"
        );
        assert_eq!(
            (
                modeless["freeText"].as_str(),
                modeless["batteryText"].as_str()
            ),
            (Some("Free: 12.0 GB"), Some("Battery: 80 %"))
        );
        let survey = panel(
            json!({ "hasModes": true, "cameraMode": 2, "capturesPhotos": true, "capturePhotosState": 3, "captureVideoState": 1 }),
        );
        assert!(
            survey["video"].is_null() && survey["photo"]["press"] == "stop",
            "survey is photo mode, and an interval capture is stopped by the same button"
        );
        assert_eq!(
            (
                survey["selectVideoEnabled"].as_bool(),
                survey["selectPhotoEnabled"].as_bool()
            ),
            (Some(false), Some(true))
        );
        let disabled = panel(
            json!({ "hasModes": true, "cameraMode": 1, "capturesVideo": true, "captureVideoState": 0, "recordTimeStr": "00:00:07" }),
        );
        assert_eq!(
            (
                disabled["video"]["enabled"].as_bool(),
                disabled["video"]["clock"].as_str()
            ),
            (Some(false), Some("00:00:07"))
        );
        assert_eq!(
            panel(json!({ "hasTracking": true }))["visible"],
            true,
            "a tracking-only camera still gets the panel"
        );
        assert_eq!(panel(json!({}))["visible"], false);
        let after_a_shot = panel(
            json!({ "hasModes": true, "cameraMode": 0, "capturesPhotos": true, "capturePhotosState": 1 }),
        );
        assert_eq!(
            (
                after_a_shot["photo"]["idle"].as_bool(),
                after_a_shot["photo"]["counted"].as_bool()
            ),
            (Some(true), Some(true)),
            "once the camera has taken a picture the count stays under the shutter, so the next press is seen to land"
        );
        assert_eq!(
            photo_video_panel(
                &json!({ "hasModes": true, "cameraMode": 0, "capturesPhotos": true, "capturePhotosState": 1 }),
                true,
                0,
                false
            )["photo"]["counted"],
            false
        );
        assert_eq!(
            (photo_count_text(7), photo_count_text(112_345)),
            ("00007".to_string(), "12345".to_string()),
            "('00000' + count).slice(-5)"
        );
    }

    #[test]
    fn a_camera_mid_capture_cannot_be_switched_out_of_its_mode() {
        let view = |camera: Value| {
            camera_view(
                &Fake::new(
                    json!({ "kind": "null" }),
                    json!({ "kind": "object", "modelName": "ZR30", "hasModes": true })
                        .as_object()
                        .unwrap()
                        .clone()
                        .into_iter()
                        .chain(camera.as_object().unwrap().clone())
                        .collect::<serde_json::Map<_, _>>()
                        .into(),
                ),
                &[],
            )["canChangeMode"]
                .clone()
        };
        assert_eq!(
            view(json!({ "cameraMode": 0, "capturePhotosState": 1 })),
            true
        );
        assert_eq!(
            view(json!({ "cameraMode": 0, "capturePhotosState": 3 })),
            false,
            "an interval capture holds photo mode, as the video selector waits for CapturePhotosStateIdle"
        );
        assert_eq!(
            view(json!({ "cameraMode": 2, "capturePhotosState": 2, "captureVideoState": 1 })),
            false,
            "survey waits for its photo, not the recording"
        );
        assert_eq!(
            view(json!({ "cameraMode": 1, "captureVideoState": 0, "capturePhotosState": 2 })),
            false,
            "with video capture Disabled the photo selector is disabled, whatever the photo capture is doing"
        );
        let recording = camera_view(
            &Fake::new(
                json!({ "kind": "null" }),
                json!({ "kind": "object", "modelName": "ZR30", "cameraMode": 1, "captureVideoState": 2, "capturesPhotos": true, "capturesVideo": true, "hasModes": true }),
            ),
            &[],
        );
        assert_eq!(recording["canChangeMode"], false);
        assert_eq!(
            recording["canRecord"], true,
            "the record control stays live while recording, because it is what stops it"
        );
        let idle = camera_view(
            &Fake::new(
                json!({ "kind": "null" }),
                json!({ "kind": "object", "modelName": "ZR30", "cameraMode": 1, "captureVideoState": 1, "capturesPhotos": true, "capturesVideo": true, "hasModes": true }),
            ),
            &[],
        );
        assert_eq!(idle["canChangeMode"], true);
        let fixed = camera_view(
            &Fake::new(
                json!({ "kind": "null" }),
                json!({ "kind": "object", "modelName": "Fixed", "cameraMode": 1, "videoCaptureStatus": 0, "capturesVideo": true, "hasModes": false }),
            ),
            &[],
        );
        assert_eq!(
            fixed["canChangeMode"], false,
            "a camera with no modes is never offered a mode change"
        );
    }

    #[test]
    fn the_switcher_is_told_every_camera_and_not_just_the_open_one() {
        let view = camera_view(
            &Fake::new(
                json!({ "kind": "object" }),
                json!({ "kind": "object", "modelName": "Sony ILCE-7" }),
            ),
            &[],
        );
        assert_eq!(
            view["labels"],
            json!(["Sony ILCE-7", "Thermal"]),
            "the only field any head read off vehicle.cameraManager, and this view carried the current camera alone"
        );
        assert_eq!(view["choices"], 2);
        assert_eq!(
            view["model"], "Sony ILCE-7",
            "the open camera is still named separately from the list it sits in"
        );
    }

    #[test]
    fn the_camera_control_reads_like_the_swift_model() {
        let view = camera_view(
            &Fake::new(
                json!({ "kind": "null" }),
                json!({ "kind": "object", "modelName": "ZR30", "vendor": "SIYI", "cameraMode": 1, "captureVideoState": 2, "recordTimeStr": "00:01:15", "storageStatus": 2, "storageFreeStr": "12 GB", "capturesPhotos": true, "capturesVideo": true, "hasModes": true, "batteryRemaining": 80 }),
            ),
            &[],
        );
        assert_eq!(view["present"], true);
        assert_eq!(view["title"], "ZR30");
        assert_eq!(view["modeText"], "Video");
        assert_eq!(view["stateText"], "Recording 00:01:15");
        assert_eq!(view["clockText"], "00:01:15");
        assert_eq!(view["storageText"], "12 GB");
        assert_eq!(
            view["shotsText"], "42",
            "shots is trigger points received, not a frame counter, so the fixed-width reading that would justify padding is not what the number is"
        );
        assert_eq!(
            view["shotPoints"].as_array().unwrap().len(),
            2,
            "the core counted the photos and never said where they were taken - a head could report 42 shots and draw none of them, while QGC marks every one on the map"
        );
        assert_eq!(view["shotPoints"][0]["latitude"], 47.397);
        assert_eq!(view["batteryText"], "80%");
        assert_eq!(
            view["canPhoto"], true,
            "a recording camera in video mode still grabs a frame from the stream"
        );
        assert_eq!(view["canRecord"], true);
        let none = camera_view(
            &Fake::new(json!({ "kind": "null" }), json!({ "kind": "null" })),
            &[],
        );
        assert_eq!(none["present"], false);
        assert_eq!(none["title"], "Camera");
        assert_eq!(none["canRecord"], false);
    }
    #[test]
    fn the_camera_status_numbers_are_the_ones_the_cpp_and_the_dialect_declare() {
        let header = std::fs::read_to_string(concat!(
            env!("CARGO_MANIFEST_DIR"),
            "/../src/Camera/MavlinkCameraControlInterface.h"
        ))
        .unwrap_or_default();
        assert!(
            header.contains("enum PhotoCaptureStatus"),
            "this guard reads MavlinkCameraControlInterface.h, which declares the states these gates branch on; without it the two copies drift in silence"
        );

        let ordinals = |name: &str| -> Vec<(String, i64)> {
            header
                .split_once(&format!("enum {name}"))
                .and_then(|(_, rest)| rest.split_once('{'))
                .and_then(|(_, body)| body.split_once('}'))
                .map(|(body, _)| {
                    body.lines()
                        .map(|line| line.split("//").next().unwrap_or(""))
                        .collect::<Vec<_>>()
                        .join(" ")
                })
                .unwrap_or_default()
                .split(',')
                .map(|entry| entry.trim().to_string())
                .filter(|entry| !entry.is_empty())
                .scan(0i64, |next, entry| {
                    let (name, value) = match entry.split_once('=') {
                        Some((name, given)) => (
                            name.trim().to_string(),
                            given.trim().parse().unwrap_or(*next),
                        ),
                        None => (entry.clone(), *next),
                    };
                    *next = value + 1;
                    Some((name, value))
                })
                .collect()
        };

        let photo = ordinals("PhotoCaptureStatus");
        let at = |list: &[(String, i64)], name: &str| {
            list.iter().find(|(n, _)| n == name).map(|(_, v)| *v)
        };
        assert_eq!(
            at(&photo, "PHOTO_CAPTURE_IDLE"),
            Some(PHOTO_CAPTURE_IDLE),
            "canPhoto is refused unless the camera is idle, so this number decides whether the shutter is offered at all"
        );
        assert_eq!(
            at(&photo, "PHOTO_CAPTURE_IN_PROGRESS"),
            Some(PHOTO_CAPTURE_IN_PROGRESS)
        );
        assert_eq!(
            at(&photo, "PHOTO_CAPTURE_INTERVAL_IDLE"),
            Some(PHOTO_CAPTURE_INTERVAL_IDLE),
            "and the two interval states are the only ones canStopPhoto accepts, so a wrong one hides the stop button mid-timelapse"
        );
        assert_eq!(
            at(&photo, "PHOTO_CAPTURE_INTERVAL_IN_PROGRESS"),
            Some(PHOTO_CAPTURE_INTERVAL_IN_PROGRESS)
        );
        assert_eq!(
            at(
                &ordinals("VideoCaptureStatus"),
                "VIDEO_CAPTURE_STATUS_STOPPED"
            ),
            Some(VIDEO_CAPTURE_STOPPED)
        );

        assert_eq!(
            STORAGE_NOT_SUPPORTED,
            mavlink::dialects::ardupilotmega::StorageStatus::STORAGE_STATUS_NOT_SUPPORTED as i64,
            "the C++ aliases its StorageStatus straight to the MAVLink one, so the dialect is the source here rather than the header"
        );
    }

    #[test]
    fn a_session_that_has_taken_no_photographs_says_so_rather_than_counting_to_five_digits() {
        struct Fresh;
        impl Backend for Fresh {
            fn get(&self, _p: &str) -> String {
                json!({ "kind": "null" }).to_string()
            }
            fn get_fields(&self, path: &str, _f: &str) -> String {
                match path {
                    "vehicle.cameraTriggerPoints" => {
                        json!({ "kind": "object", "count": 0 }).to_string()
                    }
                    "vehicle.cameraManager.currentCameraInstance" => {
                        json!({ "kind": "object", "modelName": "ZR30" }).to_string()
                    }
                    _ => json!({ "kind": "null" }).to_string(),
                }
            }
            fn set(&self, _p: &str, _v: &str) -> String {
                String::new()
            }
            fn invoke(&self, _p: &str, _a: &str) -> String {
                String::new()
            }
            fn watch(&self, _p: &[String]) {}
        }

        assert_eq!(
            camera_view(&Fresh, &[])["shotsText"],
            "\u{2014}",
            "zero padded to five digits read 'Photos taken 00000' on a fresh session - the padding suits a camera's own frame counter and shots is vehicle.cameraTriggerPoints.count, which is trigger points received"
        );
    }

    struct Previews(Value);

    impl Backend for Previews {
        fn get(&self, path: &str) -> String {
            match path {
                "video.previews" => json!({ "kind": "value", "value": self.0 }).to_string(),
                _ => json!({ "kind": "null" }).to_string(),
            }
        }
        fn get_fields(&self, path: &str, _fields: &str) -> String {
            self.get(path)
        }
        fn set(&self, _path: &str, _value: &str) -> String {
            String::new()
        }
        fn invoke(&self, _path: &str, _args: &str) -> String {
            String::new()
        }
        fn watch(&self, _paths: &[String]) {}
    }

    #[test]
    fn a_preview_names_the_channel_a_head_hands_its_surface_to_and_says_how_it_plays() {
        let front = "http://falcon:8889/whep/front";
        let preview = |previews: Value, uri: &str| {
            video_preview_view(&Previews(previews), &[uri.to_string()])
        };
        let shown = |decoding: bool, problem: &str| json!({ "uri": front, "decoding": decoding, "problem": problem, "pipeline": "whepsrc ! nativesink" });
        let playing = preview(json!([null, shown(true, "")]), front);
        assert_eq!(
            (
                &playing["channel"],
                &playing["playing"],
                &playing["text"],
                &playing["pipeline"]
            ),
            (
                &json!(3),
                &json!(true),
                &json!(""),
                &json!("whepsrc ! nativesink")
            ),
            "the second preview slot is native channel 3, after the main and picture in picture"
        );
        assert_eq!(
            preview(json!([shown(false, "")]), front)["text"],
            "Connecting\u{2026}"
        );
        let failing = preview(json!([shown(false, "No answer from falcon:8889.")]), front);
        assert_eq!(
            (&failing["text"], &failing["trying"]),
            (&json!("No answer from falcon:8889."), &json!(true)),
            "a failing preview says why while the core keeps retrying it"
        );
        let waiting = preview(json!([null, null]), front);
        assert_eq!(
            (&waiting["channel"], &waiting["trying"], &waiting["text"]),
            (&Value::Null, &json!(true), &json!("Connecting\u{2026}")),
            "a preview just watched waits for the core to give it a free channel"
        );
        let full = preview(json!([shown(true, "")]), "http://falcon:8889/whep/belly");
        assert_eq!(
            (&full["channel"], &full["trying"], &full["text"]),
            (
                &Value::Null,
                &json!(false),
                &json!("Open the camera to watch it.")
            ),
            "with every channel taken, and on a host that plays no previews, the preview says so"
        );
        assert_eq!(
            preview(json!([]), "rtsp://falcon:8554/front")["kind"],
            "refused"
        );
    }
}
