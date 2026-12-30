use crate::hid;
use crate::pump::PumpMode;
use crate::utils::u16le_from;
use hidapi::HidDevice;
use serde_json::{json, Map, Value};

#[derive(Debug, Clone, PartialEq)]
pub enum MeasurementType {
  String,
  Float,
  Int,
}

#[derive(Debug, Clone)]
pub struct Measurement {
  pub name: String,
  pub value: String,
  pub units: Option<String>,
  pub measurement_type: MeasurementType,
}

impl Measurement {
  fn text(name: &str, value: String) -> Self {
    Self {
      name: name.into(),
      value,
      units: None,
      measurement_type: MeasurementType::String,
    }
  }

  fn milli(name: &str, milli: u32, units: &str) -> Self {
    Self {
      name: name.into(),
      value: format!("{}.{:03}", milli / 1000, milli % 1000),
      units: Some(units.into()),
      measurement_type: MeasurementType::Float,
    }
  }

  fn rpm(name: &str, rpm: u16) -> Self {
    Self {
      name: name.into(),
      value: rpm.to_string(),
      units: Some("RPM".into()),
      measurement_type: MeasurementType::Int,
    }
  }
}

fn measurements_json(measurements: &[Measurement]) -> Result<Value, String> {
  let mut output = Map::new();
  for m in measurements {
    let value = match m.measurement_type {
      MeasurementType::String => json!(m.value),
      MeasurementType::Float | MeasurementType::Int => Value::Number(
        m.value
          .parse()
          .map_err(|_| format!("Invalid value for {}", m.name))?,
      ),
    };
    let mut entry = json!({ "value": value });
    if let Some(units) = &m.units {
      entry["units"] = json!(units);
    }
    output.insert(m.name.to_lowercase().replace(' ', "_"), entry);
  }
  Ok(Value::Object(output))
}

fn decode(
  report: &[u8; 64],
  manufacturer: Option<String>,
  product: Option<String>,
) -> Vec<Measurement> {
  let mut measurements = Vec::new();
  if let Some(name) = manufacturer {
    measurements.push(Measurement::text("Manufacturer", name));
  }
  if let Some(name) = product {
    measurements.push(Measurement::text("Product", name));
  }

  let version = format!("{}.{}.{}", report[2] >> 4, report[2] & 0xf, report[3]);
  measurements.push(Measurement::text("Firmware", version));

  // Match the kernel's integer millidegrees and millipercent exactly.
  let temp = u32::from(report[8]) * 1000 + u32::from(report[7]) * 1000 / 255;
  measurements.push(Measurement::milli("Liquid temperature", temp, "°C"));
  let channel = |name: &str, offset: usize| {
    let rpm = u16le_from(report, offset + 1);
    let duty = u32::from(report[offset]) * 100000 / 255;
    [
      Measurement::rpm(&format!("{name} speed"), rpm),
      Measurement::milli(&format!("{name} duty"), duty, "%"),
    ]
  };
  measurements.extend(channel("Pump", 28));
  let mode = PumpMode::try_from(report[24])
    .map(|mode| format!("{mode:?}"))
    .unwrap_or_else(|_| "Unknown".into());
  measurements.push(Measurement::text("Pump mode", mode));
  measurements.extend(channel("Fan 1", 14));
  measurements.extend(channel("Fan 2", 21));
  measurements
}

pub fn get_measurements(device: &HidDevice) -> Result<Vec<Measurement>, String> {
  let report = hid::read_status(device)?;
  Ok(decode(
    &report,
    device.get_manufacturer_string().ok().flatten(),
    device.get_product_string().ok().flatten(),
  ))
}

#[cfg(target_os = "linux")]
fn parse_raw_report(raw: &str) -> Result<[u8; 64], String> {
  let mut report = [0; 64];
  let mut fields = raw.split_ascii_whitespace();
  for byte in &mut report {
    let field = fields.next().ok_or("Short sysfs status report")?;
    if field.len() != 2 || !field.bytes().all(|b| b.is_ascii_hexdigit()) {
      return Err(format!("Invalid sysfs report byte: {field}"));
    }
    *byte = u8::from_str_radix(field, 16).map_err(|e| e.to_string())?;
  }
  if fields.next().is_some() {
    return Err("Oversized sysfs status report".into());
  }
  hid::validate_status(&report)?;
  Ok(report)
}

#[cfg(target_os = "linux")]
fn module_measurements(driver: &std::path::Path) -> Result<Option<Vec<Measurement>>, String> {
  use std::fs;
  use std::io::ErrorKind;

  let entries = match fs::read_dir(driver) {
    Ok(entries) => entries,
    Err(e) if e.kind() == ErrorKind::NotFound => return Ok(None),
    Err(e) => return Err(format!("Cannot list {}: {e}", driver.display())),
  };
  let prefix = format!("0003:{:04X}:{:04X}.", hid::VENDOR_ID, hid::PRODUCT_ID);
  for entry in entries {
    let entry = entry.map_err(|e| e.to_string())?;
    if !entry.file_name().to_string_lossy().starts_with(&prefix) {
      continue;
    }
    // One snapshot avoids mixing samples across a cache refresh. Do not
    // open hidraw here: the module defers polling while it is in use.
    let dev = entry.path();
    let path = dev.join("raw_report");
    let raw =
      fs::read_to_string(&path).map_err(|e| format!("Cannot read {}: {e}", path.display()))?;
    let report = parse_raw_report(&raw)?;
    let usb_string = |name| {
      fs::read_to_string(dev.join("../..").join(name))
        .ok()
        .map(|s| s.trim_end().to_owned())
    };
    return Ok(Some(decode(
      &report,
      usb_string("manufacturer"),
      usb_string("product"),
    )));
  }
  Ok(None)
}

pub fn read_measurements() -> Result<Vec<Measurement>, String> {
  #[cfg(target_os = "linux")]
  if let Some(measurements) =
    module_measurements(std::path::Path::new("/sys/bus/hid/drivers/liquidrust_hid"))?
  {
    return Ok(measurements);
  }
  get_measurements(&hid::get_device(hid::VENDOR_ID, hid::PRODUCT_ID)?)
}

pub fn print_measurements(measurements: &[Measurement], print_json: bool) -> Result<(), String> {
  if print_json {
    println!("{:#}", measurements_json(measurements)?);
  } else {
    for measurement in measurements {
      print!("{}: {}", measurement.name, measurement.value);
      if let Some(units) = &measurement.units {
        print!(" {units}");
      }
      println!();
    }
  }
  Ok(())
}

#[cfg(test)]
mod tests {
  use super::*;

  // Captured from the H115i, also used in module/tests/sample.h.
  fn sample() -> [u8; 64] {
    let mut report = [0; 64];
    report[..31].copy_from_slice(&[
      0xff, 0xc8, 0x11, 0x20, 0x10, 0x06, 0x00, 0x30, 0x1d, 0x00, 0x00, 0x55, 0xe8, 0x03, 0x55,
      0x00, 0x00, 0x00, 0x55, 0xe8, 0x03, 0x55, 0x00, 0x00, 0x01, 0xbf, 0x00, 0x00, 0xbf, 0xfb,
      0x08,
    ]);
    report[63] = 0xc3;
    report
  }

  #[test]
  fn telemetry_matches_kernel_units() {
    let report = sample();
    hid::validate_status(&report).unwrap();
    let measurements = decode(&report, Some("Corsair".into()), None);
    let output = measurements_json(&measurements).unwrap();
    assert_eq!(output["manufacturer"]["value"], "Corsair");
    assert!(output.get("product").is_none());
    assert_eq!(output["firmware"]["value"], "1.1.32");
    assert_eq!(
      output["liquid_temperature"],
      json!({"value": 29.188, "units": "°C"})
    );
    assert_eq!(output["pump_speed"], json!({"value": 2299, "units": "RPM"}));
    assert_eq!(output["pump_duty"], json!({"value": 74.901, "units": "%"}));
    assert_eq!(output["pump_mode"]["value"], "Balanced");
    assert_eq!(output["fan_1_speed"]["value"], 0);
    assert_eq!(output["fan_2_duty"]["value"], 33.333);
  }

  #[test]
  fn fan_channels_and_unknown_mode_are_distinct() {
    let mut report = sample();
    report[14..17].copy_from_slice(&[0, 0x34, 0x12]);
    report[21..24].copy_from_slice(&[255, 0x45, 0x23]);
    report[24] = 0xff;
    let output = measurements_json(&decode(&report, None, None)).unwrap();
    assert_eq!(output["fan_1_speed"]["value"], 0x1234);
    assert_eq!(output["fan_2_speed"]["value"], 0x2345);
    assert_eq!(output["fan_1_duty"]["value"], 0.0);
    assert_eq!(output["fan_2_duty"]["value"], 100.0);
    assert_eq!(output["pump_mode"]["value"], "Unknown");
    assert!(PumpMode::try_from(report[24]).is_err());
  }

  #[test]
  fn rejects_bad_headers_and_checksums() {
    assert!(hid::validate_status(&[0; 64]).is_err());
    let mut report = sample();
    report[0] = 0;
    assert!(hid::validate_status(&report).is_err());
    report = sample();
    report[7] ^= 1;
    assert!(hid::validate_status(&report).unwrap_err().contains("CRC8"));
  }

  #[cfg(target_os = "linux")]
  #[test]
  fn sysfs_requires_one_complete_report() {
    let raw = sample()
      .iter()
      .map(|b| format!("{b:02x} "))
      .collect::<String>();
    assert_eq!(parse_raw_report(&format!("{raw}\n")).unwrap(), sample());
    assert!(parse_raw_report(&raw[3..]).is_err());
    assert!(parse_raw_report(&format!("{raw}00")).is_err());
    assert!(parse_raw_report(&raw.replacen("ff", "gg", 1)).is_err());
    assert!(parse_raw_report(&raw.replace("c3", "00")).is_err());
  }
}
