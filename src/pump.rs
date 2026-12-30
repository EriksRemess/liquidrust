use crate::hid::{read_status, write_to_device};
use clap::ValueEnum;
use hidapi::HidDevice;

pub const PUMP_MODE_OFFSET: u8 = 0x17 - 3;

#[derive(Debug, ValueEnum, Clone, Copy, PartialEq, Eq)]
pub enum PumpMode {
  Quiet = 0x0,
  Balanced = 0x1,
  Extreme = 0x2,
}

impl TryFrom<u8> for PumpMode {
  type Error = String;

  fn try_from(mode: u8) -> Result<Self, String> {
    match mode {
      0 => Ok(Self::Quiet),
      1 => Ok(Self::Balanced),
      2 => Ok(Self::Extreme),
      _ => Err(format!("Unknown pump mode 0x{mode:02x}")),
    }
  }
}

impl PumpMode {
  pub fn value(self) -> u8 {
    self as u8
  }
}

pub fn set_pump_mode(device: &HidDevice, mode: u8) -> Result<(), String> {
  let mode = PumpMode::try_from(mode)?;
  let mut data = [0u8; 60];
  data[0..8].copy_from_slice(&[0x0, 0xff, 0x5, 0xff, 0xff, 0xff, 0xff, 0xff]);
  data[0x1d - 3] = 7;
  data[PUMP_MODE_OFFSET as usize] = mode.value();
  write_to_device(device, 0x14, Some(0), Some(&data))
}

pub fn get_pump_mode(device: &HidDevice) -> Result<PumpMode, String> {
  PumpMode::try_from(read_status(device)?[24])
}
