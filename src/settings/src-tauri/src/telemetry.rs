use crate::{
    community_widgets_dir, data_dir, enqueue_loader_command, install_dir, replace_file_atomic,
};
use serde::{Deserialize, Serialize};
use std::{fs, path::PathBuf};
use windows_sys::Win32::Security::Cryptography::{
    BCryptGenRandom, BCRYPT_USE_SYSTEM_PREFERRED_RNG,
};

#[derive(Deserialize, Serialize)]
#[serde(rename_all = "camelCase")]
struct Consent {
    enabled: bool,
    installation_id: Option<String>,
}

fn consent_path() -> Result<PathBuf, String> {
    Ok(community_widgets_dir()?
        .with_file_name("Telemetry")
        .join("consent.json"))
}

fn read_consent(path: &std::path::Path) -> Result<Option<Consent>, String> {
    match fs::read(path) {
        Ok(bytes) => serde_json::from_slice(&bytes)
            .map(Some)
            .map_err(|e| e.to_string()),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(error) => Err(error.to_string()),
    }
}

fn installation_id() -> Result<String, String> {
    let mut bytes = [0u8; 16];
    let status = unsafe {
        BCryptGenRandom(
            std::ptr::null_mut(),
            bytes.as_mut_ptr(),
            bytes.len() as u32,
            BCRYPT_USE_SYSTEM_PREFERRED_RNG,
        )
    };
    if status < 0 {
        return Err("Windows could not generate an installation ID.".to_owned());
    }
    Ok(bytes.iter().map(|byte| format!("{byte:02x}")).collect())
}

#[tauri::command]
pub fn read_telemetry_consent() -> Result<Option<bool>, String> {
    let path = consent_path()?;
    Ok(read_consent(&path)?.map(|consent| consent.enabled))
}

#[tauri::command]
pub fn save_telemetry_consent(enabled: bool) -> Result<(), String> {
    let path = consent_path()?;
    let consent = read_consent(&path).ok().flatten();
    let installation_id = if enabled {
        let previous = consent
            .filter(|value| value.enabled)
            .and_then(|value| value.installation_id);
        Some(match previous {
            Some(id) => id,
            None => installation_id()?,
        })
    } else {
        None
    };
    fs::create_dir_all(path.parent().ok_or("Telemetry directory unavailable")?)
        .map_err(|e| e.to_string())?;
    let temporary = path.with_extension("json.tmp");
    fs::write(
        &temporary,
        serde_json::to_vec(&Consent {
            enabled,
            installation_id,
        })
        .map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;
    replace_file_atomic(&temporary, &path)
}

pub fn record_settings_error(kind: &str) -> Result<(), String> {
    if !matches!(kind, "ScriptError" | "UnhandledRejection" | "NativePanic")
        || read_telemetry_consent()? != Some(true)
    {
        return Ok(());
    }
    enqueue_loader_command(
        &data_dir(&install_dir()?),
        "settingsTelemetryError",
        Some(serde_json::json!({ "kind": kind })),
    )
}

#[tauri::command]
pub fn report_settings_error(kind: String) -> Result<(), String> {
    record_settings_error(&kind)
}
