PIO ?= pio
ENV ?= nano
PORT_ARG = $(if $(PORT),--upload-port $(PORT),)
ARDUINO_CLI ?= arduino-cli
FQBN ?= arduino:avr:nano:cpu=atmega328
LOCAL_LIBRARIES := $(CURDIR)/libraries

.PHONY: build master buzzer upload-master upload-buzzer clean devices \
	arduino-setup arduino-build arduino-master arduino-buzzer

build: master buzzer

master:
	$(PIO) run -d NF24-BK-MASTER -e $(ENV)

buzzer:
	$(PIO) run -d NF24-BK-BUZZER -e $(ENV)

upload-master:
	$(PIO) run -d NF24-BK-MASTER -e $(ENV) -t upload $(PORT_ARG)

upload-buzzer:
	$(PIO) run -d NF24-BK-BUZZER -e $(ENV) -t upload $(PORT_ARG)

clean:
	$(PIO) run -d NF24-BK-MASTER -e $(ENV) -t clean
	$(PIO) run -d NF24-BK-BUZZER -e $(ENV) -t clean

devices:
	$(PIO) device list

arduino-setup:
	$(ARDUINO_CLI) core update-index
	$(ARDUINO_CLI) core install arduino:avr@1.8.8
	$(ARDUINO_CLI) lib install RF24@1.6.1 DFRobotDFPlayerMini@1.0.6

arduino-build: arduino-master arduino-buzzer

arduino-master:
	$(ARDUINO_CLI) compile --clean --fqbn $(FQBN) \
		--libraries "$(LOCAL_LIBRARIES)" "$(CURDIR)/NF24-BK-MASTER"

arduino-buzzer:
	$(ARDUINO_CLI) compile --clean --fqbn $(FQBN) \
		--libraries "$(LOCAL_LIBRARIES)" "$(CURDIR)/NF24-BK-BUZZER"
