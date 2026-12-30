use clap::Parser;
use liquidrust::colors::{gradient, parse_color, rainbow, set_color, set_colors};
use liquidrust::pump::PumpMode;
use liquidrust::{fans, hid, info, pump};
use std::process::ExitCode;

#[derive(Parser)]
#[command(author, version, about, long_about = None)]
struct Args {
  /// Output in JSON format
  #[arg(short, long)]
  json: bool,
  /// RGB color
  #[arg(short, long)]
  color: Option<String>,
  /// Gradient color 1
  #[arg(short = 'a', long, requires = "gradient2")]
  gradient1: Option<String>,
  /// Gradient color 2
  #[arg(short = 'b', long, requires = "gradient1")]
  gradient2: Option<String>,
  /// Rainbow
  #[arg(short, long)]
  rainbow: bool,
  /// Device info & measurements
  #[arg(short, long)]
  info: bool,
  /// Set the pump mode
  #[arg(short, long, value_enum)]
  pump: Option<PumpMode>,
  /// Set the fan speed percentage (20-100)
  #[arg(short, long, value_parser = clap::value_parser!(u32).range(20..=100))]
  fan: Option<u32>,
  /// Test direct HID access, bypassing sysfs
  #[arg(short, long)]
  test: bool,
}

fn run(args: Args) -> Result<(), String> {
  let controls = args.color.is_some()
    || args.gradient1.is_some()
    || args.rainbow
    || args.pump.is_some()
    || args.fan.is_some();
  if !controls && !args.test {
    return info::print_measurements(&info::read_measurements()?, args.json);
  }

  let device = hid::get_device(hid::VENDOR_ID, hid::PRODUCT_ID)?;
  if let Some(color_str) = args.color {
    let color = parse_color(&color_str)?;
    set_color(&device, color)?;
    eprintln!("Setting single color to #{color:06X}");
  }
  if let (Some(first), Some(last)) = (args.gradient1, args.gradient2) {
    let start = parse_color(&first)?;
    let end = parse_color(&last)?;
    set_colors(&device, gradient(start, end))?;
    eprintln!("Setting hex color gradient from #{start:06X} to #{end:06X}");
  }
  if args.rainbow {
    set_colors(&device, rainbow())?;
    eprintln!("Setting rainbow colors");
  }
  if let Some(mode) = args.pump {
    pump::set_pump_mode(&device, mode.value())?;
    eprintln!("Setting pump mode to {mode:?}");
  }
  if let Some(fan) = args.fan {
    fans::set_fan_mode(&device, fan)?;
    eprintln!("Setting fan speed to {fan}%");
  }
  if args.info || args.json {
    // Use the same handle after control writes to avoid the module's cached sample.
    info::print_measurements(&info::get_measurements(&device)?, args.json)?;
  }
  Ok(())
}

fn main() -> ExitCode {
  match run(Args::parse()) {
    Ok(()) => ExitCode::SUCCESS,
    Err(error) => {
      eprintln!("liquidrust: {error}");
      ExitCode::FAILURE
    }
  }
}

#[cfg(test)]
mod tests {
  use super::*;

  #[test]
  fn validate_controls_before_opening_hid() {
    for speed in ["19", "101"] {
      assert!(Args::try_parse_from(["liquidrust", "--fan", speed]).is_err());
    }
    for speed in ["20", "100"] {
      assert!(Args::try_parse_from(["liquidrust", "--fan", speed]).is_ok());
    }
    assert!(Args::try_parse_from(["liquidrust", "-a", "FFFFFF"]).is_err());
    assert!(Args::try_parse_from(["liquidrust", "-a", "FFFFFF", "-b", "000000"]).is_ok());
  }
}
