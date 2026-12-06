use std::collections::BTreeMap;
use std::sync::{Mutex, PoisonError};
use std::time::Duration;

use serde_json::Value;

const CLIENT_ID: &str = "aircast-qgc";
const TOKEN_EXCHANGE_GRANT: &str = "urn:ietf:params:oauth:grant-type:token-exchange";
const ACCESS_TOKEN_TYPE: &str = "urn:ietf:params:oauth:token-type:access_token";
const VIEW_SCOPE: &str = "sfu:view";
const FRESH_MS: i64 = 120_000;
const REFUSED_RETRY_MS: i64 = 15_000;
const MINT_TIMEOUT: Duration = Duration::from_secs(15);
const DEVICE_ID_LENGTH: usize = 36;
const DEVICE_ID_DASHES: [usize; 4] = [8, 13, 18, 23];

#[derive(Debug, Clone, Default, PartialEq)]
pub struct Viewer {
    asked_ms: i64,
    asking: bool,
    token: Option<String>,
}

static VIEWERS: Mutex<BTreeMap<String, Viewer>> = Mutex::new(BTreeMap::new());

fn device_id(segment: &str) -> bool {
    segment.len() == DEVICE_ID_LENGTH
        && segment
            .char_indices()
            .all(|(at, letter)| match DEVICE_ID_DASHES.contains(&at) {
                true => letter == '-',
                false => letter.is_ascii_hexdigit(),
            })
}

pub fn device_of(endpoint: &str) -> Option<String> {
    let url = url::Url::parse(endpoint.trim()).ok()?;
    let segments: Vec<&str> = url.path_segments()?.collect();
    segments
        .windows(2)
        .find(|pair| pair[0] == "whep" && device_id(pair[1]))
        .map(|pair| pair[1].to_string())
}

pub fn due(viewer: Option<&Viewer>, now_ms: i64) -> bool {
    viewer.is_none_or(|held| {
        let wait = match held.token {
            Some(_) => FRESH_MS,
            None => REFUSED_RETRY_MS,
        };
        !held.asking && now_ms - held.asked_ms >= wait
    })
}

pub fn shown(viewer: Option<&Viewer>) -> Option<String> {
    let held = viewer?;
    held.token.clone().or_else(|| held.asking.then(String::new))
}

pub fn exchange_form(subject: &str, device: &str) -> String {
    url::form_urlencoded::Serializer::new(String::new())
        .append_pair("grant_type", TOKEN_EXCHANGE_GRANT)
        .append_pair("client_id", CLIENT_ID)
        .append_pair("scope", VIEW_SCOPE)
        .append_pair("subject_token", subject)
        .append_pair("subject_token_type", ACCESS_TOKEN_TYPE)
        .append_pair("device_id", device)
        .finish()
}

fn access_token(answer: Result<(u16, Vec<u8>), String>) -> Result<String, String> {
    let (status, body) = answer?;
    serde_json::from_slice::<Value>(&body)
        .ok()
        .filter(|_| (200..300).contains(&status))
        .and_then(|parsed| parsed.get("access_token")?.as_str().map(str::to_string))
        .filter(|token| !token.is_empty())
        .ok_or_else(|| format!("HTTP {status}"))
}

fn minted(base: &str, session: &str, device: &str) -> Result<String, String> {
    let bearer = format!("Bearer {session}");
    let subject = access_token(crate::http::send(
        "POST",
        &crate::account::endpoint(base, "/v1/oauth2/session-token"),
        &[
            ("Authorization", bearer.as_str()),
            ("Accept", "application/json"),
        ],
        None,
        MINT_TIMEOUT,
    ))?;
    access_token(crate::http::send(
        "POST",
        &crate::account::endpoint(base, "/v1/oauth2/token"),
        &[
            ("Content-Type", "application/x-www-form-urlencoded"),
            ("Accept", "application/json"),
        ],
        Some(exchange_form(&subject, device).as_bytes()),
        MINT_TIMEOUT,
    ))
}

fn viewers() -> std::sync::MutexGuard<'static, BTreeMap<String, Viewer>> {
    VIEWERS.lock().unwrap_or_else(PoisonError::into_inner)
}

pub fn token_for(endpoint: &str) -> Option<String> {
    let device = device_of(endpoint)?;
    let (base, session) = crate::account::session()?;
    let now_ms = crate::hub::wall_ms();
    let mut held = viewers();
    if due(held.get(&device), now_ms) {
        let before = held.get(&device).and_then(|viewer| viewer.token.clone());
        held.insert(
            device.clone(),
            Viewer {
                asked_ms: now_ms,
                asking: true,
                token: before,
            },
        );
        let asked = device.clone();
        let _ = crate::background::spawn("groundstation-cloud-video", move || {
            let answer = minted(&base, &session, &asked);
            if let Err(reason) = &answer {
                log::warn!("No viewer token for the cloud camera on {asked}: {reason}");
            }
            viewers().insert(
                asked,
                Viewer {
                    asked_ms: now_ms,
                    asking: false,
                    token: answer.ok(),
                },
            );
        });
    }
    shown(held.get(&device))
}

#[cfg(test)]
mod tests {
    use super::*;

    const DEVICE: &str = "729e5346-b7af-42f3-8780-71d5b6688d53";

    #[test]
    fn only_a_cloud_camera_address_names_the_drone_it_belongs_to() {
        assert_eq!(
            device_of(&format!("https://sfu.aircast.one/api/v1/whep/{DEVICE}/cam")).as_deref(),
            Some(DEVICE)
        );
        assert_eq!(device_of("http://100.64.0.18:8889/cam/whep"), None);
        assert_eq!(
            device_of("https://owel.d.aircast.one/fly/whep/viewpro/whep"),
            None
        );
        assert_eq!(device_of("udp://0.0.0.0:5600"), None);
    }

    #[test]
    fn the_player_waits_for_the_first_token_and_keeps_the_old_one_while_a_new_one_is_fetched() {
        assert_eq!(shown(None), None);
        let first = Viewer {
            asked_ms: 0,
            asking: true,
            token: None,
        };
        assert_eq!(shown(Some(&first)).as_deref(), Some(""));
        let renewing = Viewer {
            asked_ms: FRESH_MS,
            asking: true,
            token: Some("old".to_string()),
        };
        assert_eq!(shown(Some(&renewing)).as_deref(), Some("old"));
        let refused = Viewer {
            asked_ms: 0,
            asking: false,
            token: None,
        };
        assert_eq!(
            shown(Some(&refused)),
            None,
            "with no token to be had the player asks without one and the refusal is shown"
        );
    }

    #[test]
    fn a_token_is_renewed_before_it_ages_out_and_a_refusal_is_asked_again_sooner() {
        assert!(due(None, 0));
        let held = Viewer {
            asked_ms: 1_000,
            asking: false,
            token: Some("t".to_string()),
        };
        assert!(!due(Some(&held), 1_000 + FRESH_MS - 1));
        assert!(due(Some(&held), 1_000 + FRESH_MS));
        let refused = Viewer {
            token: None,
            ..held.clone()
        };
        assert!(due(Some(&refused), 1_000 + REFUSED_RETRY_MS));
        let asking = Viewer {
            asking: true,
            ..held
        };
        assert!(!due(Some(&asking), i64::MAX));
    }

    #[test]
    fn the_exchange_asks_for_a_view_of_one_drone_on_the_apps_own_client() {
        assert_eq!(
            exchange_form("a b", DEVICE),
            format!(
                "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Atoken-exchange&client_id=aircast-qgc&scope=sfu%3Aview&subject_token=a+b&subject_token_type=urn%3Aietf%3Aparams%3Aoauth%3Atoken-type%3Aaccess_token&device_id={DEVICE}"
            )
        );
    }
}
