#include "NF24BK.h"

namespace nf24bk {

const uint8_t kMasterAddress[kRadioAddressWidth] = {
    0xA1, 'M', 'S', 'T', 'R'};
const uint8_t kBroadcastAddress[kRadioAddressWidth] = {
    kBroadcastDeviceId, 'B', 'Z', 'R', 0x01};

DebouncedButton::DebouncedButton(uint8_t pin,
                                 uint32_t debounceMilliseconds)
    : pin_(pin),
      debounceMilliseconds_(debounceMilliseconds),
      rawPressed_(false),
      stablePressed_(false),
      rawChangedAt_(0) {}

void DebouncedButton::begin() {
  pinMode(pin_, INPUT_PULLUP);
  rawPressed_ = readPressed();
  stablePressed_ = rawPressed_;
  rawChangedAt_ = millis();
}

ButtonEvent DebouncedButton::update(uint32_t now) {
  const bool pressed = readPressed();
  if (pressed != rawPressed_) {
    rawPressed_ = pressed;
    rawChangedAt_ = now;
  }

  if (stablePressed_ != rawPressed_ &&
      static_cast<uint32_t>(now - rawChangedAt_) >=
          debounceMilliseconds_) {
    stablePressed_ = rawPressed_;
    return stablePressed_ ? ButtonEvent::Pressed : ButtonEvent::Released;
  }

  return ButtonEvent::None;
}

bool DebouncedButton::isPressed() const {
  return stablePressed_;
}

bool DebouncedButton::isRawPressed() const {
  return rawPressed_;
}

bool DebouncedButton::readPressed() const {
  return digitalRead(pin_) == LOW;
}

bool isKnownCommand(Command command) {
  switch (command) {
    case Command::ButtonPressed:
    case Command::LightOn:
    case Command::LightOff:
    case Command::ArmRound:
      return true;
  }
  return false;
}

bool initializeRadio(RF24& radio) {
  if (!radio.begin() || !radio.isChipConnected()) {
    return false;
  }

  radio.setAddressWidth(kRadioAddressWidth);
  radio.setChannel(kRadioChannel);
  if (!radio.setDataRate(RF24_1MBPS)) {
    return false;
  }
  radio.setPALevel(RF24_PA_LOW);
  radio.setAutoAck(true);
  radio.setRetries(kRadioRetryDelay, kRadioRetryCount);
  radio.disableDynamicPayloads();
  radio.setPayloadSize(sizeof(Message));
  radio.setCRCLength(RF24_CRC_16);
  radio.flush_rx();
  radio.flush_tx();
  return radio.isChipConnected();
}

void buzzerAddress(uint8_t buzzerId,
                   uint8_t address[kRadioAddressWidth]) {
  address[0] = buzzerId;
  address[1] = 'B';
  address[2] = 'Z';
  address[3] = 'R';
  address[4] = 0x01;
}

Message makeMessage(uint8_t round, uint8_t device, Command command) {
  const Message message = {kProtocolVersion, round, device, command};
  return message;
}

}  // namespace nf24bk
