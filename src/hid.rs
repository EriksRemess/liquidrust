use crate::utils::{crc8, random_byte};
use hidapi::{HidApi, HidDevice};

pub const VENDOR_ID: u16 = 0x1b1c;
pub const PRODUCT_ID: u16 = 0x0c21;
const STATUS: u8 = 0xff;

fn output_report(command: u8, feature: Option<u8>, data: Option<&[u8; 60]>) -> [u8; 65] {
  // HIDAPI needs a zero report ID before the cooler's 64-byte payload.
  let mut request = [0; 65];
  let payload = &mut request[1..];
  payload[0] = 0x3f;
  let start = if let Some(feature) = feature {
    payload[1] = random_byte() | feature;
    payload[2] = command;
    3
  } else {
    payload[1] = if command == STATUS {
      STATUS
    } else {
      random_byte() | command
    };
    2
  };
  if let Some(data) = data {
    payload[start..start + data.len()].copy_from_slice(data);
  }
  payload[63] = crc8(&payload[1..63]);
  request
}

pub fn write_to_device(
  device: &HidDevice,
  command: u8,
  feature: Option<u8>,
  data: Option<&[u8; 60]>,
) -> Result<(), String> {
  let request = output_report(command, feature, data);
  let written = device
    .write(&request)
    .map_err(|e| format!("HID write failed: {e}"))?;
  if written != request.len() {
    return Err(format!(
      "Short HID write: {written} of {} bytes",
      request.len()
    ));
  }
  Ok(())
}

pub fn read_from_device(device: &HidDevice) -> Result<[u8; 64], String> {
  // Leave room to detect an oversized report rather than silently truncating it.
  let mut input = [0; 65];
  let len = device
    .read_timeout(&mut input, 1000)
    .map_err(|e| format!("HID read failed: {e}"))?;
  if len == 0 {
    return Err("Timed out waiting for the cooler".into());
  }
  input[..len]
    .try_into()
    .map_err(|_| format!("Expected 64 HID bytes, received {len}"))
}

pub(crate) fn validate_status(report: &[u8; 64]) -> Result<(), String> {
  // The cooler increments its own counter in steps of eight.
  if report[0] != 0xff || report[1] == 0 || report[1] & 7 != 0 {
    return Err("Invalid cooler status header".into());
  }
  if report[63] != crc8(&report[1..63]) {
    return Err("Cooler status CRC8 check failed".into());
  }
  Ok(())
}

pub(crate) fn read_status(device: &HidDevice) -> Result<[u8; 64], String> {
  // Earlier control commands on this handle may have queued replies.
  let mut pending = [0; 65];
  for _ in 0..64 {
    if device
      .read_timeout(&mut pending, 0)
      .map_err(|e| format!("HID read failed: {e}"))?
      == 0
    {
      write_to_device(device, STATUS, None, None)?;
      let report = read_from_device(device)?;
      validate_status(&report)?;
      return Ok(report);
    }
  }
  Err("Cooler is busy, could not clear pending HID reports".into())
}

pub fn get_device(vendor_id: u16, product_id: u16) -> Result<HidDevice, String> {
  let api = HidApi::new().map_err(|e| format!("Failed to initialize HID: {e}"))?;
  let mut error = format!("Device {vendor_id:04x}:{product_id:04x} not found");
  for dev in api.device_list() {
    if dev.vendor_id() == vendor_id && dev.product_id() == product_id {
      match dev.open_device(&api) {
        Ok(device) => return Ok(device),
        Err(e) => error = format!("Cannot open {vendor_id:04x}:{product_id:04x}: {e}"),
      }
    }
  }
  Err(error)
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn unnumbered_status_request() {
    let request = output_report(STATUS, None, None);
    assert_eq!(&request[..3], &[0, 0x3f, 0xff]);
    assert_eq!(&request[3..64], &[0; 61]);
    assert_eq!(request[64], 0x87);
  }

  #[test]
  fn control_payload_offsets_exclude_report_id() {
    let data = [0x55; 60];
    let cooling = output_report(0x14, Some(0), Some(&data));
    assert_eq!(&cooling[..2], &[0, 0x3f]);
    assert_eq!(cooling[2] & 7, 0);
    assert_eq!(cooling[3], 0x14);
    assert_eq!(cooling[4..64], data);
    assert_eq!(cooling[64], crc8(&cooling[2..64]));
    let rgb = output_report(4, None, Some(&data));
    assert_eq!(rgb[2] & 7, 4);
    assert_eq!(rgb[3..63], data);
    assert_eq!(rgb[64], crc8(&rgb[2..64]));
  }
}
