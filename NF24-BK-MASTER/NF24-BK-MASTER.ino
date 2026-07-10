#include <Arduino.h>
#include <DFRobotDFPlayerMini.h>
#include <EEPROM.h>
#include <NF24BK.h>
#include <RF24.h>
#include <SPI.h>
#include <SoftwareSerial.h>

void setup();
void loop();

namespace {

constexpr uint8_t kRadioCePin = 9;
constexpr uint8_t kRadioCsnPin = 10;
constexpr uint8_t kResetButtonPin = 5;
constexpr uint8_t kDfPlayerRxPin = 3;
constexpr uint8_t kDfPlayerTxPin = 2;
constexpr uint32_t kDfPlayerPowerOnDelayMilliseconds = 1500;
constexpr uint32_t kButtonDebounceMilliseconds = 30;
constexpr uint8_t kAudioVolume = 30;
constexpr uint8_t kCommandSendAttempts = 3;
constexpr uint8_t kRoundCommitTransmissions = 3;
static_assert(kRoundCommitTransmissions > 0 &&
                  kRoundCommitTransmissions <= 8,
              "Commit result mask supports 1-8 transmissions");
constexpr uint8_t kAllRoundCommitCopiesFailed = static_cast<uint8_t>(
    (1U << kRoundCommitTransmissions) - 1U);
constexpr uint8_t kRoundJournalMagic = 0xB7;
constexpr uint8_t kRoundJournalSlots = 2;
static_assert(kRoundJournalSlots == 2,
              "Round journal selection expects exactly two slots");

constexpr uint8_t kBuzzerIds[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
constexpr size_t kBuzzerCount = sizeof(kBuzzerIds) / sizeof(kBuzzerIds[0]);
static_assert(kBuzzerCount > 0, "At least one buzzer must be configured");

enum class RoundState : uint8_t {
  Resetting,
  Armed,
  Locked
};

enum class ResetPhase : uint8_t {
  TurningLightsOff,
  WaitingForRelease,
  PreparingBuzzers,
  CommittingRound,
  WaitingForRetryPress
};

struct RoundJournalRecord {
  uint8_t magic;
  uint8_t protocolVersion;
  uint8_t sequence;
  uint8_t round;
  uint8_t checksum;
  uint8_t checksumInverse;
};

static_assert(sizeof(RoundJournalRecord) == 6,
              "Unexpected EEPROM journal record size");

RF24 radio(kRadioCePin, kRadioCsnPin);
SoftwareSerial dfPlayerSerial(kDfPlayerRxPin, kDfPlayerTxPin);
DFRobotDFPlayerMini dfPlayer;
nf24bk::DebouncedButton resetButton(kResetButtonPin,
                                     kButtonDebounceMilliseconds);

RoundState roundState = RoundState::Resetting;
ResetPhase resetPhase = ResetPhase::TurningLightsOff;
bool configurationValid = false;
bool radioAvailable = false;
bool audioInterfaceInitialized = false;
bool audioAvailable = false;
uint8_t currentRound = 0;
uint8_t winnerId = nf24bk::kInvalidDeviceId;
size_t resetBuzzerIndex = 0;
uint8_t unconfirmedPreparationCount = 0;
bool roundJournalAvailable = false;
uint8_t roundJournalSlot = 0;
uint8_t roundJournalSequence = 0;

const __FlashStringHelper* commandName(nf24bk::Command command) {
  switch (command) {
    case nf24bk::Command::ButtonPressed:
      return F("ButtonPressed");
    case nf24bk::Command::LightOn:
      return F("LightOn");
    case nf24bk::Command::LightOff:
      return F("LightOff");
    case nf24bk::Command::ArmRound:
      return F("ArmRound");
  }
  return F("Unknown");
}

uint8_t updateCrc8(uint8_t crc, uint8_t value) {
  crc ^= value;
  for (uint8_t bit = 0; bit < 8; ++bit) {
    crc = (crc & 0x80U)
              ? static_cast<uint8_t>((crc << 1) ^ 0x07U)
              : static_cast<uint8_t>(crc << 1);
  }
  return crc;
}

uint8_t roundJournalChecksum(const RoundJournalRecord& record) {
  uint8_t crc = 0;
  crc = updateCrc8(crc, record.magic);
  crc = updateCrc8(crc, record.protocolVersion);
  crc = updateCrc8(crc, record.sequence);
  return updateCrc8(crc, record.round);
}

bool isValidRoundJournalRecord(const RoundJournalRecord& record) {
  const uint8_t expectedChecksum = roundJournalChecksum(record);
  return record.magic == kRoundJournalMagic &&
         record.protocolVersion == nf24bk::kProtocolVersion &&
         record.checksum == expectedChecksum &&
         record.checksumInverse == static_cast<uint8_t>(~expectedChecksum);
}

int roundJournalAddress(uint8_t slot) {
  return static_cast<int>(slot) * sizeof(RoundJournalRecord);
}

bool isNewerJournalSequence(uint8_t candidate, uint8_t current) {
  const uint8_t difference = static_cast<uint8_t>(candidate - current);
  return difference != 0 && difference < 128;
}

void loadRoundJournal() {
  RoundJournalRecord records[kRoundJournalSlots];
  bool valid[kRoundJournalSlots];

  for (uint8_t slot = 0; slot < kRoundJournalSlots; ++slot) {
    EEPROM.get(roundJournalAddress(slot), records[slot]);
    valid[slot] = isValidRoundJournalRecord(records[slot]);
  }

  if (!valid[0] && !valid[1]) {
    currentRound = 0;
    Serial.println(F("No valid round journal; starting from round 0"));
    return;
  }

  if (valid[1] &&
      (!valid[0] ||
       isNewerJournalSequence(records[1].sequence, records[0].sequence))) {
    roundJournalSlot = 1;
  } else {
    roundJournalSlot = 0;
  }

  roundJournalAvailable = true;
  roundJournalSequence = records[roundJournalSlot].sequence;
  currentRound = records[roundJournalSlot].round;
  Serial.print(F("Last reserved round from EEPROM journal: "));
  Serial.println(currentRound);
}

bool saveRoundJournal() {
  const uint8_t nextSlot =
      roundJournalAvailable ? static_cast<uint8_t>(roundJournalSlot ^ 1U) : 0;
  const uint8_t nextSequence =
      roundJournalAvailable ? static_cast<uint8_t>(roundJournalSequence + 1) : 0;

  RoundJournalRecord record = {
      kRoundJournalMagic,
      nf24bk::kProtocolVersion,
      nextSequence,
      currentRound,
      0,
      0};
  record.checksum = roundJournalChecksum(record);
  record.checksumInverse = static_cast<uint8_t>(~record.checksum);
  const int address = roundJournalAddress(nextSlot);

  // Invalidate first and publish the marker last. A power loss during any of
  // the body writes therefore leaves this slot invalid and the other slot
  // available as the recovery record.
  EEPROM.update(address, 0);
  EEPROM.update(address + 1, record.protocolVersion);
  EEPROM.update(address + 2, record.sequence);
  EEPROM.update(address + 3, record.round);
  EEPROM.update(address + 4, record.checksum);
  EEPROM.update(address + 5, record.checksumInverse);
  EEPROM.update(address, record.magic);

  RoundJournalRecord verification;
  EEPROM.get(address, verification);
  if (!isValidRoundJournalRecord(verification) ||
      verification.sequence != record.sequence ||
      verification.round != record.round) {
    Serial.println(F("EEPROM round journal verification failed"));
    return false;
  }

  roundJournalAvailable = true;
  roundJournalSlot = nextSlot;
  roundJournalSequence = nextSequence;
  return true;
}

bool validateBuzzerConfiguration() {
  bool valid = true;

  for (size_t index = 0; index < kBuzzerCount; ++index) {
    const uint8_t deviceId = kBuzzerIds[index];
    if (!nf24bk::isValidBuzzerId(deviceId)) {
      Serial.print(F("Configuration error: invalid buzzer ID "));
      Serial.println(deviceId);
      valid = false;
    }

    for (size_t other = index + 1; other < kBuzzerCount; ++other) {
      if (deviceId == kBuzzerIds[other]) {
        Serial.print(F("Configuration error: duplicate buzzer ID "));
        Serial.println(deviceId);
        valid = false;
      }
    }
  }

  return valid;
}

bool isAllowedBuzzer(uint8_t deviceId) {
  for (const uint8_t allowedId : kBuzzerIds) {
    if (allowedId == deviceId) {
      return true;
    }
  }
  return false;
}

void initializeAudio() {
  dfPlayerSerial.begin(9600);
  audioAvailable = dfPlayer.begin(dfPlayerSerial);
  audioInterfaceInitialized = true;

  if (!audioAvailable) {
    Serial.println(F("DFPlayer unavailable or SD card missing; continuing without audio"));
    return;
  }

  // Some compatible modules announce the card correctly but never return
  // command ACK frames. Detection above still uses ACK; normal playback uses
  // no-ACK commands so one missing feedback frame cannot disable audio.
  dfPlayer.begin(dfPlayerSerial, false, false);
  dfPlayer.setTimeOut(500);
  dfPlayer.volume(kAudioVolume);
  Serial.println(F("DFPlayer online"));
}

void printDfPlayerError(uint16_t errorCode) {
  Serial.print(F("DFPlayer error "));
  Serial.print(errorCode);
  Serial.print(F(": "));

  switch (errorCode) {
    case Busy:
      Serial.println(F("card not found"));
      audioAvailable = false;
      break;
    case Sleeping:
      Serial.println(F("module sleeping"));
      break;
    case SerialWrongStack:
      Serial.println(F("serial frame error"));
      break;
    case CheckSumNotMatch:
      Serial.println(F("checksum mismatch"));
      break;
    case FileIndexOut:
      Serial.println(F("file index out of range"));
      break;
    case FileMismatch:
      Serial.println(F("file not found"));
      break;
    case Advertise:
      Serial.println(F("advertise interruption"));
      break;
    default:
      Serial.println(F("unknown error"));
      break;
  }
}

void serviceAudio() {
  if (!audioInterfaceInitialized) {
    return;
  }

  while (dfPlayer.available()) {
    const uint8_t eventType = dfPlayer.readType();
    const uint16_t eventValue = dfPlayer.read();

    switch (eventType) {
      case DFPlayerCardInserted:
        Serial.println(F("DFPlayer SD card inserted; waiting for online status"));
        break;
      case DFPlayerCardOnline:
        audioAvailable = true;
        dfPlayer.volume(kAudioVolume);
        Serial.println(F("DFPlayer SD card online"));
        break;
      case DFPlayerCardRemoved:
        audioAvailable = false;
        Serial.println(F("DFPlayer SD card removed; audio disabled"));
        break;
      case DFPlayerPlayFinished:
        Serial.print(F("DFPlayer track finished: "));
        Serial.println(eventValue);
        break;
      case DFPlayerError:
        printDfPlayerError(eventValue);
        break;
      case TimeOut:
        audioAvailable = false;
        Serial.println(F("DFPlayer timeout"));
        break;
      case WrongStack:
        Serial.println(F("DFPlayer invalid response"));
        break;
      default:
        Serial.print(F("DFPlayer event "));
        Serial.print(eventType);
        Serial.print(F(", value "));
        Serial.println(eventValue);
        break;
    }
  }
}

void pauseAudio() {
  if (audioAvailable) {
    dfPlayer.pause();
  }
}

void playWinnerAudio(uint8_t deviceId) {
  if (!audioAvailable) {
    Serial.println(F("Winner selected, but audio is unavailable"));
    return;
  }

  Serial.print(F("Playing /MP3/"));
  if (deviceId < 10) {
    Serial.print(F("000"));
  } else if (deviceId < 100) {
    Serial.print(F("00"));
  } else {
    Serial.print(F("0"));
  }
  Serial.print(deviceId);
  Serial.println(F(".mp3"));
  dfPlayer.playMp3Folder(deviceId);
}

bool sendCommandToBuzzer(uint8_t deviceId, nf24bk::Command command,
                         uint8_t round) {
  if (!radioAvailable) {
    Serial.println(F("Radio unavailable; command not sent"));
    return false;
  }

  uint8_t destination[nf24bk::kRadioAddressWidth];
  nf24bk::buzzerAddress(deviceId, destination);
  const nf24bk::Message message =
      nf24bk::makeMessage(round, deviceId, command);

  radio.stopListening(destination);
  bool delivered = false;
  uint8_t attemptsUsed = 0;

  for (uint8_t attempt = 1; attempt <= kCommandSendAttempts; ++attempt) {
    attemptsUsed = attempt;
    const bool writeSucceeded = radio.write(&message, sizeof(message));
    if (writeSucceeded) {
      delivered = true;
      break;
    }

    Serial.print(F("Radio delivery failed: "));
    Serial.print(commandName(command));
    Serial.print(F(" to buzzer "));
    Serial.print(deviceId);
    Serial.print(F(", attempt "));
    Serial.println(attempt);
  }

  radio.startListening();

  Serial.print(delivered ? F("Delivered ") : F("Delivery failed for "));
  Serial.print(commandName(command));
  Serial.print(F(" to buzzer "));
  Serial.print(deviceId);
  Serial.print(F(" after "));
  Serial.print(attemptsUsed);
  Serial.println(attemptsUsed == 1 ? F(" attempt") : F(" attempts"));
  return delivered;
}

uint8_t transmitRoundCommit() {
  const nf24bk::Message message = nf24bk::makeMessage(
      currentRound, nf24bk::kBroadcastDeviceId,
      nf24bk::Command::ArmRound);

  radio.stopListening(nf24bk::kBroadcastAddress);
  radio.setAutoAck(false);
  uint8_t failedTransmissionMask = 0;

  for (uint8_t copy = 1; copy <= kRoundCommitTransmissions; ++copy) {
    const bool writeSucceeded = radio.write(&message, sizeof(message));
    if (!writeSucceeded) {
      failedTransmissionMask |= static_cast<uint8_t>(1U << (copy - 1));
    }
  }

  radio.setAutoAck(true);
  radio.startListening();
  return failedTransmissionMask;
}

void logRoundCommitResult(uint8_t failedTransmissionMask) {
  for (uint8_t copy = 1; copy <= kRoundCommitTransmissions; ++copy) {
    const bool failed =
        failedTransmissionMask & static_cast<uint8_t>(1U << (copy - 1));
    Serial.print(failed ? F("Failed to transmit") : F("Transmitted"));
    Serial.print(F(" round commit copy "));
    Serial.print(copy);
    Serial.print(F(" for round "));
    Serial.println(currentRound);
  }
}

void discardIncomingMessages() {
  nf24bk::Message discarded;
  while (radio.available()) {
    radio.read(&discarded, sizeof(discarded));
  }
}

void enterResetting() {
  roundState = RoundState::Resetting;
  resetPhase = ResetPhase::TurningLightsOff;
  resetBuzzerIndex = 0;
  unconfirmedPreparationCount = 0;
  winnerId = nf24bk::kInvalidDeviceId;
  pauseAudio();

  if (radioAvailable) {
    radio.flush_rx();
  }

  Serial.print(F("Resetting round "));
  Serial.println(currentRound);
}

void serviceResetting() {
  discardIncomingMessages();

  switch (resetPhase) {
    case ResetPhase::TurningLightsOff:
      if (resetBuzzerIndex < kBuzzerCount) {
        sendCommandToBuzzer(kBuzzerIds[resetBuzzerIndex],
                            nf24bk::Command::LightOff, currentRound);
        ++resetBuzzerIndex;
        return;
      }

      radio.flush_rx();
      currentRound = static_cast<uint8_t>(currentRound + 1);
      resetPhase = ResetPhase::WaitingForRelease;
      Serial.print(F("Prepared round "));
      Serial.println(currentRound);
      return;

    case ResetPhase::WaitingForRelease:
      if (!resetButton.isPressed()) {
        resetBuzzerIndex = 0;
        unconfirmedPreparationCount = 0;
        resetPhase = ResetPhase::PreparingBuzzers;
      }
      return;

    case ResetPhase::PreparingBuzzers:
      if (resetButton.isRawPressed() || resetButton.isPressed()) {
        resetBuzzerIndex = 0;
        unconfirmedPreparationCount = 0;
        resetPhase = ResetPhase::WaitingForRelease;
        radio.flush_rx();
        return;
      }

      if (resetBuzzerIndex < kBuzzerCount) {
        const bool preparationConfirmed = sendCommandToBuzzer(
            kBuzzerIds[resetBuzzerIndex], nf24bk::Command::ArmRound,
            currentRound);
        if (!preparationConfirmed) {
          ++unconfirmedPreparationCount;
        }
        ++resetBuzzerIndex;
        return;
      }

      radio.flush_rx();
      resetPhase = ResetPhase::CommittingRound;
      return;

    case ResetPhase::CommittingRound: {
      if (resetButton.isRawPressed() || resetButton.isPressed()) {
        resetBuzzerIndex = 0;
        unconfirmedPreparationCount = 0;
        resetPhase = ResetPhase::WaitingForRelease;
        radio.flush_rx();
        return;
      }

      if (unconfirmedPreparationCount == kBuzzerCount) {
        Serial.println(F("No buzzer preparation was acknowledged; round not armed"));
        Serial.println(F("Press and release reset to retry"));
        resetPhase = ResetPhase::WaitingForRetryPress;
        return;
      }

      // Persist before the no-ACK commit. If power is lost during the commit,
      // the next boot advances past this round instead of reusing it.
      const bool roundPersisted = saveRoundJournal();
      if (!roundPersisted) {
        Serial.println(F("Round not armed because EEPROM journal write failed"));
        Serial.println(F("Press and release reset to retry"));
        resetPhase = ResetPhase::WaitingForRetryPress;
        return;
      }

      const uint8_t failedCommitMask = transmitRoundCommit();
      logRoundCommitResult(failedCommitMask);
      if (failedCommitMask == kAllRoundCommitCopiesFailed) {
        Serial.println(F("All round commit transmissions failed; round not armed"));
        Serial.println(F("Press and release reset to retry"));
        resetPhase = ResetPhase::WaitingForRetryPress;
        return;
      }

      radio.flush_rx();
      roundState = RoundState::Armed;
      if (unconfirmedPreparationCount > 0) {
        Serial.print(F("Warning: preparation ACK missing for "));
        Serial.print(unconfirmedPreparationCount);
        Serial.println(F(" buzzer(s); see delivery log"));
      }
      Serial.print(F("Round armed: "));
      Serial.println(currentRound);
      return;
    }

    case ResetPhase::WaitingForRetryPress:
      if (resetButton.isPressed()) {
        Serial.println(F("Retry requested; release reset to prepare again"));
        resetBuzzerIndex = 0;
        unconfirmedPreparationCount = 0;
        resetPhase = ResetPhase::WaitingForRelease;
      }
      return;
  }
}

bool validateIncomingMessage(const nf24bk::Message& message) {
  if (message.version != nf24bk::kProtocolVersion) {
    Serial.print(F("Ignored message with protocol version "));
    Serial.println(message.version);
    return false;
  }

  if (!nf24bk::isKnownCommand(message.command)) {
    Serial.println(F("Ignored message with unknown command"));
    return false;
  }

  if (!nf24bk::isValidBuzzerId(message.device) ||
      !isAllowedBuzzer(message.device)) {
    Serial.print(F("Ignored message from unknown buzzer "));
    Serial.println(message.device);
    return false;
  }

  if (message.round != currentRound) {
    Serial.print(F("Ignored stale message for round "));
    Serial.println(message.round);
    return false;
  }

  if (message.command != nf24bk::Command::ButtonPressed) {
    Serial.print(F("Ignored invalid uplink command "));
    Serial.println(commandName(message.command));
    return false;
  }

  return true;
}

void processIncomingMessages() {
  while (radio.available()) {
    nf24bk::Message message;
    radio.read(&message, sizeof(message));

    if (roundState != RoundState::Armed) {
      Serial.println(F("Ignored button event: round is not armed"));
      continue;
    }

    if (!validateIncomingMessage(message)) {
      continue;
    }

    roundState = RoundState::Locked;
    winnerId = message.device;
    Serial.print(F("Round locked by buzzer "));
    Serial.println(winnerId);

    sendCommandToBuzzer(winnerId, nf24bk::Command::LightOn,
                        currentRound);
    playWinnerAudio(winnerId);
  }
}

}  // namespace

void setup() {
  Serial.begin(57600);
  Serial.println(F("NF24BK master starting"));
  loadRoundJournal();

  resetButton.begin();
  configurationValid = validateBuzzerConfiguration();

  // On a cold power-up the Nano starts before some DFPlayer-compatible
  // modules have finished bringing up their controller and SD card. Serial
  // monitor previously hid this race by resetting the already-powered Nano.
  delay(kDfPlayerPowerOnDelayMilliseconds);
  initializeAudio();

  if (!configurationValid) {
    Serial.println(F("Master disabled because the buzzer list is invalid"));
    return;
  }

  radioAvailable = nf24bk::initializeRadio(radio);
  if (!radioAvailable) {
    Serial.println(F("RF24 initialization failed; check wiring and 3.3 V power"));
    return;
  }

  radio.openReadingPipe(1, nf24bk::kMasterAddress);
  radio.startListening();
  Serial.println(F("RF24 master listening"));
  enterResetting();
}

void loop() {
  const uint32_t now = millis();
  const nf24bk::ButtonEvent resetEvent = resetButton.update(now);

  if (configurationValid && radioAvailable) {
    if (resetEvent == nf24bk::ButtonEvent::Pressed &&
        roundState != RoundState::Resetting) {
      enterResetting();
    }

    if (roundState != RoundState::Resetting &&
        resetButton.isRawPressed()) {
      discardIncomingMessages();
    } else if (roundState == RoundState::Resetting) {
      serviceResetting();
    } else {
      processIncomingMessages();
    }
  }

  serviceAudio();
}
