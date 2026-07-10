#ifndef NF24BK_H
#define NF24BK_H

#include <Arduino.h>
#include <RF24.h>

namespace nf24bk {

constexpr uint8_t kProtocolVersion = 1;
constexpr uint8_t kInvalidDeviceId = 0;
constexpr uint8_t kMinBuzzerId = 1;
constexpr uint8_t kMaxBuzzerId = 254;
constexpr uint8_t kBroadcastDeviceId = 255;

constexpr uint8_t kRadioAddressWidth = 5;
constexpr uint8_t kRadioChannel = 76;
constexpr uint8_t kRadioRetryDelay = 5;
constexpr uint8_t kRadioRetryCount = 15;

extern const uint8_t kMasterAddress[kRadioAddressWidth];
extern const uint8_t kBroadcastAddress[kRadioAddressWidth];

enum class Command : uint8_t {
  ButtonPressed = 1,
  LightOn = 2,
  LightOff = 3,
  ArmRound = 4
};

struct Message {
  uint8_t version;
  uint8_t round;
  uint8_t device;
  Command command;
};

static_assert(sizeof(Message) == 4, "Unexpected RF message size");
static_assert(sizeof(Command) == 1, "Unexpected command size");

enum class ButtonEvent : uint8_t {
  None,
  Pressed,
  Released
};

class DebouncedButton {
 public:
  DebouncedButton(uint8_t pin, uint32_t debounceMilliseconds);

  void begin();
  ButtonEvent update(uint32_t now);
  bool isPressed() const;
  bool isRawPressed() const;

 private:
  bool readPressed() const;

  const uint8_t pin_;
  const uint32_t debounceMilliseconds_;
  bool rawPressed_;
  bool stablePressed_;
  uint32_t rawChangedAt_;
};

constexpr bool isValidBuzzerId(uint8_t deviceId) {
  return deviceId >= kMinBuzzerId && deviceId <= kMaxBuzzerId;
}

constexpr bool isCurrentOrNewerRound(uint8_t candidate, uint8_t current) {
  return static_cast<uint8_t>(candidate - current) < 128;
}

static_assert(isCurrentOrNewerRound(0, 255),
              "Round freshness must support uint8_t wraparound");
static_assert(!isCurrentOrNewerRound(254, 255),
              "The immediately previous round must be stale");

bool isKnownCommand(Command command);
bool initializeRadio(RF24& radio);
void buzzerAddress(uint8_t buzzerId,
                   uint8_t address[kRadioAddressWidth]);
Message makeMessage(uint8_t round, uint8_t device, Command command);

}  // namespace nf24bk

#endif  // NF24BK_H
