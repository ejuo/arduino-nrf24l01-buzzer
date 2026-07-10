#include <Arduino.h>
#include <NF24BK.h>
#include <RF24.h>
#include <SPI.h>

void setup();
void loop();

namespace {

constexpr uint8_t kRadioCePin = 9;
constexpr uint8_t kRadioCsnPin = 10;
constexpr uint8_t kButtonPin = 5;
constexpr uint8_t kLightPin = 4;
constexpr uint32_t kButtonDebounceMilliseconds = 30;

// Change this value for every physical buzzer and keep the master's allow-list
// in sync. Values 0 and 255 are reserved by the protocol.
constexpr uint8_t kBuzzerId = 1;
static_assert(nf24bk::isValidBuzzerId(kBuzzerId),
              "Buzzer ID must be in the range 1-254");

enum class BuzzerState : uint8_t {
  Unarmed,
  Prepared,
  Armed,
  Winner
};

RF24 radio(kRadioCePin, kRadioCsnPin);
nf24bk::DebouncedButton buzzerButton(kButtonPin,
                                     kButtonDebounceMilliseconds);
bool radioAvailable = false;
bool hasRound = false;
bool buttonReleaseRequired = false;
uint8_t currentRound = 0;
uint8_t preparedRound = 0;
BuzzerState buzzerState = BuzzerState::Unarmed;

void setLight(bool enabled) {
  digitalWrite(kLightPin, enabled ? HIGH : LOW);
}

void logRejectedMessage(const __FlashStringHelper* reason) {
  Serial.print(F("Ignored radio message: "));
  Serial.println(reason);
}

void processIncomingMessages() {
  uint8_t pipeNumber = 0;
  while (radio.available(&pipeNumber)) {
    nf24bk::Message message;
    radio.read(&message, sizeof(message));

    if (message.version != nf24bk::kProtocolVersion) {
      logRejectedMessage(F("unsupported protocol version"));
      continue;
    }

    if (!nf24bk::isKnownCommand(message.command)) {
      logRejectedMessage(F("unknown command"));
      continue;
    }

    const bool isRoundCommit =
        pipeNumber == 2 &&
        message.device == nf24bk::kBroadcastDeviceId;

    if (isRoundCommit) {
      if (message.command != nf24bk::Command::ArmRound) {
        logRejectedMessage(F("invalid broadcast command"));
        continue;
      }

      if (buzzerState == BuzzerState::Prepared &&
          message.round == preparedRound) {
        currentRound = preparedRound;
        hasRound = true;
        buttonReleaseRequired = buttonReleaseRequired ||
                                buzzerButton.isRawPressed() ||
                                buzzerButton.isPressed();
        buzzerState = BuzzerState::Armed;
        setLight(false);
        Serial.print(F("Round committed and armed: "));
        Serial.println(currentRound);
        continue;
      }

      if (hasRound && buzzerState == BuzzerState::Armed &&
          message.round == currentRound) {
        Serial.println(F("Ignored duplicate round commit"));
        continue;
      }

      logRejectedMessage(F("round commit without matching preparation"));
      continue;
    }

    if (pipeNumber != 1 || message.device != kBuzzerId) {
      logRejectedMessage(F("wrong device ID or radio pipe"));
      continue;
    }

    if (message.command == nf24bk::Command::ArmRound) {
      if (hasRound && message.round == currentRound &&
          (buzzerState == BuzzerState::Armed ||
           buzzerState == BuzzerState::Winner)) {
        logRejectedMessage(F("duplicate ArmRound for active round"));
        continue;
      }

      const bool roundIsFresh =
          !hasRound ||
          nf24bk::isCurrentOrNewerRound(message.round, currentRound);
      if (!roundIsFresh) {
        logRejectedMessage(F("stale ArmRound"));
        continue;
      }

      preparedRound = message.round;
      buttonReleaseRequired = buttonReleaseRequired ||
                              buzzerButton.isRawPressed() ||
                              buzzerButton.isPressed();
      buzzerState = BuzzerState::Prepared;
      setLight(false);
      Serial.print(F("Prepared for round "));
      Serial.println(preparedRound);
      continue;
    }

    if (!hasRound || message.round != currentRound) {
      logRejectedMessage(F("stale round"));
      continue;
    }

    switch (message.command) {
      case nf24bk::Command::LightOn:
        buzzerState = BuzzerState::Winner;
        setLight(true);
        Serial.println(F("Winner light on"));
        break;
      case nf24bk::Command::LightOff:
        buzzerState = BuzzerState::Unarmed;
        setLight(false);
        Serial.println(F("Winner light off"));
        break;
      case nf24bk::Command::ButtonPressed:
        logRejectedMessage(F("ButtonPressed is not a downlink command"));
        break;
      case nf24bk::Command::ArmRound:
        break;
    }
  }
}

bool sendButtonPressed() {
  const nf24bk::Message message = nf24bk::makeMessage(
      currentRound, kBuzzerId, nf24bk::Command::ButtonPressed);

  radio.stopListening(nf24bk::kMasterAddress);
  const bool delivered = radio.write(&message, sizeof(message));
  radio.startListening();

  Serial.print(F("Button event for round "));
  Serial.print(currentRound);
  Serial.println(delivered ? F(" delivered") : F(" delivery failed"));
  return delivered;
}

}  // namespace

void setup() {
  Serial.begin(57600);
  Serial.print(F("NF24BK buzzer starting, ID "));
  Serial.println(kBuzzerId);

  pinMode(kLightPin, OUTPUT);
  setLight(false);
  buzzerButton.begin();

  radioAvailable = nf24bk::initializeRadio(radio);
  if (!radioAvailable) {
    Serial.println(F("RF24 initialization failed; check wiring and 3.3 V power"));
    return;
  }

  uint8_t ownAddress[nf24bk::kRadioAddressWidth];
  nf24bk::buzzerAddress(kBuzzerId, ownAddress);
  radio.openReadingPipe(1, ownAddress);
  radio.openReadingPipe(2, nf24bk::kBroadcastAddress);
  radio.setAutoAck(2, false);
  radio.startListening();
  Serial.println(F("RF24 buzzer listening; waiting for ArmRound"));
}

void loop() {
  const uint32_t now = millis();
  const nf24bk::ButtonEvent buttonEvent = buzzerButton.update(now);

  if (!radioAvailable) {
    return;
  }

  processIncomingMessages();

  if (buttonEvent == nf24bk::ButtonEvent::Released) {
    buttonReleaseRequired = false;
    return;
  }

  if (buttonEvent != nf24bk::ButtonEvent::Pressed) {
    return;
  }

  if (buttonReleaseRequired || !hasRound ||
      buzzerState != BuzzerState::Armed) {
    buttonReleaseRequired = true;
    Serial.println(F("Button press ignored: release required or round not armed"));
    return;
  }

  sendButtonPressed();
}
