#include "Uhr.h"
#include "mqtt.h"
#include "clockWork.h"
#include <ArduinoHA.h>
#include <WiFiClient.h>
#include <ArduinoJson.h>

#define HOMEASSISTANT_DISCOVERY_TOPIC "homeassistant"

#define RETRY_INTERVALL_WITHIN_5_MINUTES 15000 // 15 Seconds
#define MAX_RETRIES_WITHIN_5_MINUTES 20

#define RETRY_INTERVALL 3600000 // 1 Hour
#define MQTT_RECONNECT_INTERVAL 5000 // Attempt reconnect every 5 seconds

long previousMillis_Stats = 0;

extern WiFiClient client;

// Static device instance for HAMqtt
static HADevice haDevice;

// Globale Instanz
Mqtt* mqttInstance = nullptr;

//------------------------------------------------------------------------------
// Konstruktor und Destruktor
//------------------------------------------------------------------------------
Mqtt::Mqtt() 
    : mqttClient(nullptr),
      matrixLight(nullptr),
      autoBrightSwitch(nullptr),
      effectSelect(nullptr),
      brightSlopeNumber(nullptr),
      brightOffsetNumber(nullptr),
      effectSpeedNumber(nullptr),
      lightSensor(nullptr),
      lastMqttReconnectAttempt(0),
      mqttConnected(false) {
    mqttInstance = this;
}

Mqtt::~Mqtt() {
    if (mqttInstance == this) {
        mqttInstance = nullptr;
    }
    // Cleanup allocated memory
    if (mqttClient) delete mqttClient;
    if (matrixLight) delete matrixLight;
    if (autoBrightSwitch) delete autoBrightSwitch;
    if (effectSelect) delete effectSelect;
    if (brightSlopeNumber) delete brightSlopeNumber;
    if (brightOffsetNumber) delete brightOffsetNumber;
    if (effectSpeedNumber) delete effectSpeedNumber;
    if (lightSensor) delete lightSensor;
}

//------------------------------------------------------------------------------
// Helper Functions
//------------------------------------------------------------------------------

/* Description:

This function processes the "state" key in the provided JSON document. If the
"state" key is present, it checks its value and sets the LED state accordingly.
The LED can be turned ON or OFF based on the value of the "state" key.

Input:

const JsonDocument &doc: The JSON document containing the "state" key.

Output:

None
*/

void Mqtt::processState(bool state, HALight *sender) {
    if (sender && mqttInstance && sender == mqttInstance->matrixLight) {
        led.setState(state); 
        if (state) {
            Serial.println("MQTT: Turning ON");
        } else {
            Serial.println("MQTT: Turning OFF");
        }
        sender->setState(state);
        parametersChanged = true;
    }
}

//------------------------------------------------------------------------------

/* Description:

This function processes the "scrolling_text" key in the provided JSON document.
If the "scrolling_text" key is present, it copies its value to the global
scrolling text buffer.

Input:

const JsonDocument &doc: The JSON document containing the "scrolling_text" key.

Output:

None
*/

void Mqtt::processScrollingText(const char* text) {
    if (text != nullptr) {
        strncpy(G.scrollingText, text, sizeof(G.scrollingText) - 1);
        G.scrollingText[sizeof(G.scrollingText) - 1] = '\0';
        parametersChanged = true;
        
        // Send update to web interface
        StaticJsonDocument<200> webDoc;
        webDoc["command"] = "scrolltext";
        webDoc["scrolling_text"] = G.scrollingText;
        char buffer[200];
        serializeJson(webDoc, buffer);
        webSocket.broadcastTXT(buffer, strlen(buffer));
    }
}

void Mqtt::processScrollingTextSpeed(HANumeric number, HANumber* sender) {
    if (!number.isSet()) {
        // the reset command was send by Home Assistant
    } else {
        // Normalize from 0-100 to 1-10
        int8_t speed = constrain((int8_t)number.toInt8(), 0, 100);
        G.effectSpeed = map(speed, 0, 100, 1, 10);
        parametersChanged = true;

        // Send update to web interface
        StaticJsonDocument<200> webDoc;
        webDoc["command"] = "speed";
        webDoc["value"] = G.effectSpeed;
        char buffer[200];
        serializeJson(webDoc, buffer);
        webSocket.broadcastTXT(buffer, strlen(buffer));        
    }

    sender->setState(number);
}

//------------------------------------------------------------------------------

/* Description:

This function processes the "color" key in the provided JSON document. If the
"color" key is present, it updates the foreground color based on the hue (h) and
saturation (s) values provided in the JSON document. The brightness component of
the color remains unchanged.

Input:

const JsonDocument &doc: The JSON document containing the "color" key.

Output:

None
*/

void Mqtt::processColor(HALight::RGBColor color, HALight *sender) {
    uint8_t r = color.red | 0;
    uint8_t g = color.green | 0;
    uint8_t b = color.blue | 0;
    
    // Direkte Umwandlung in HSB
    float h, s;
    float rf = r / 255.0f;
    float gf = g / 255.0f;
    float bf = b / 255.0f;
    
    float cmax = max(max(rf, gf), bf);
    float cmin = min(min(rf, gf), bf);
    float diff = cmax - cmin;
    
    // Berechne Hue
    if (diff == 0) {
        h = 0;
    } else if (cmax == rf) {
        h = fmod((60 * ((gf - bf) / diff) + 360), 360) / 360.0f;
    } else if (cmax == gf) {
        h = fmod((60 * ((bf - rf) / diff) + 120), 360) / 360.0f;
    } else {
        h = fmod((60 * ((rf - gf) / diff) + 240), 360) / 360.0f;
    }
    
    // Berechne Saturation
    s = (cmax == 0) ? 0 : (diff / cmax);
    
    // Behalte aktuelle Helligkeit bei
    G.color[Foreground] = HsbColor(h, s, G.color[Foreground].B);
    parametersChanged = true;
    
    // Sende Update an die Weboberfläche
    StaticJsonDocument<200> webDoc;
    webDoc["command"] = "color";
    webDoc["h"] = round(h * 360);  // Konvertiere zu 0-360 Grad
    webDoc["s"] = round(s * 100);  // Konvertiere zu 0-100%
    webDoc["v"] = round(G.color[Foreground].B * 100);  // Konvertiere zu 0-100%
    char buffer[200];
    serializeJson(webDoc, buffer);
    webSocket.broadcastTXT(buffer, strlen(buffer));
    
    sender->setRGBColor(color); // report color back to the Home Assistant
}

//------------------------------------------------------------------------------

/* Description:

This function processes the "brightness" key in the provided JSON document. If
the "brightness" key is present, it updates the brightness of the foreground
color based on the value associated with the "brightness" key. The brightness
value is expected to be in the range of 0 to 255 and is normalized to a float
between 0 and 1. The function also sets a flag indicating that parameters have
changed.

Input:

const JsonDocument &doc: The JSON document containing the "brightness" key.

Output:

None
*/

void Mqtt::processBrightness(uint8_t brightness, HALight *sender) {
    float bright = float(brightness) / 255.0f;
    bright = max(0.0f, min(1.0f, bright));
    
    G.color[Foreground] = HsbColor(
        G.color[Foreground].H,
        G.color[Foreground].S,
        bright
    );
    parametersChanged = true;
    sender->setBrightness(brightness);
}

//------------------------------------------------------------------------------

/* Description:

This function processes the "effect" key in the provided JSON document. If the
"effect" key is present, it checks its value and sets the program mode
accordingly. The program mode can be one of several predefined modes such as
Wordclock, Seconds, Digitalclock, etc.

Input:

const JsonDocument &doc: The JSON document containing the "effect" key.

Output:

None
*/

void Mqtt::processEffect(int8_t index, HASelect* sender) {
    switch (index) {
        case 0:
            G.prog = COMMAND_MODE_WORD_CLOCK;
            break;
        case 1:
            G.prog = COMMAND_MODE_SECONDS;
            break;
        case 2:
            G.prog = COMMAND_MODE_DIGITAL_CLOCK;
            break;
        case 3:
            G.prog = COMMAND_MODE_SCROLLINGTEXT;
            break;
        case 4:
            G.prog = COMMAND_MODE_RAINBOWCYCLE;
            break;
        case 5:
            G.prog = COMMAND_MODE_RAINBOW;
            break;
        case 6:
            G.prog = COMMAND_MODE_COLOR;
            break;
        case 7:
            G.prog = COMMAND_MODE_SYMBOL;
            break;
        default:
            return;
    }
    G.progInit = true;
    parametersChanged = true;

    sender->setState(index);
}

void Mqtt::onMqttConnected() {
    Serial.println("MQTT connected - HAEntities auto-discovered!");
    // HAMqtt library handles all state publishing automatically
}

void Mqtt::onMqttMessage(const char *topic, const uint8_t *payload, uint16_t length) {
    Serial.printf("MQTT message received at topic %s\n", topic);

    if (!mqttInstance) return;

    // The ArduinoHA library handles all entity messages automatically
    // through the registered callbacks (processScrollingText, etc.)
    // This is here for any custom message handling if needed
}
//------------------------------------------------------------------------------

/* Description:

This function initializes an MQTT client connection on an ESP8266 device using
the PubSubClient library. It sets up the MQTT client with the provided MQTT
server address, port, client ID, and other optional parameters such as user
credentials and topic subscription.

Input:

None
Output:

None
*/

void Mqtt::setup() {
    // Initialize HADevice
    uint8_t mac[6];
    WiFi.macAddress(mac);
    
    haDevice.setUniqueId(mac, sizeof(mac));
    haDevice.setName(G.mqtt.clientId);
    haDevice.setSoftwareVersion(VERSION);
    haDevice.setManufacturer("ESPWortuhr");
    haDevice.setModel("Wortuhr");
    haDevice.setAvailability(true);
    haDevice.enableSharedAvailability();
    haDevice.enableLastWill();

    IPAddress ip = WiFi.localIP();
    char configUrl[32];
    sprintf(configUrl, "http://%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    haDevice.setConfigurationUrl(configUrl);

    // Initialize MQTT client with HADevice
    mqttClient = new HAMqtt(client, haDevice);
    mqttClient->setDiscoveryPrefix("homeassistant");
    mqttClient->setDataPrefix(G.mqtt.topic);

    // Get MAC address for unique IDs (last 3 bytes)
    char macStr[7];
    snprintf(macStr, 7, "%02x%02x%02x", mac[3], mac[4], mac[5]);

    // =============================================================================
    // HALight - Matrix (Main Light Control)
    // =============================================================================
    char matID[40];
    sprintf(matID, "%s_matrix", macStr);
    matrixLight = new HALight(matID, HALight::BrightnessFeature | HALight::RGBFeature);
    matrixLight->setName("Matrix Display");
    matrixLight->setIcon("mdi:clock-digital");
    matrixLight->onStateCommand(processState);
    matrixLight->onBrightnessCommand(processBrightness);
    matrixLight->onRGBColorCommand(processColor);
    matrixLight->setCurrentState(true);
    matrixLight->setBrightness(G.effectBri);

    // =============================================================================
    // HASwitch - Auto Brightness
    // =============================================================================
    char autoBrightID[40];
    sprintf(autoBrightID, "%s_auto_brightness", macStr);
    autoBrightSwitch = new HASwitch(autoBrightID);
    autoBrightSwitch->setName("Auto Brightness");
    autoBrightSwitch->setIcon("mdi:brightness-auto");
    autoBrightSwitch->onCommand(processAutobrightSwitch);
    autoBrightSwitch->setState(G.autoBrightEnabled != 0);

    // =============================================================================
    // HANumber - Brightness Offset (normalized to 0-100)
    // =============================================================================
    char brightOffsetID[40];
    sprintf(brightOffsetID, "%s_brightness_offset", macStr);
    brightOffsetNumber = new HANumber(brightOffsetID);
    brightOffsetNumber->setName("Brightness Offset");
    brightOffsetNumber->setIcon("mdi:brightness-5");
    brightOffsetNumber->setMin(0.0);
    brightOffsetNumber->setMax(100.0);
    brightOffsetNumber->setStep(1.0);
    brightOffsetNumber->setMode(HANumber::ModeSlider);
    brightOffsetNumber->setUnitOfMeasurement("%");
    brightOffsetNumber->onCommand(processBrightOffset);

    // =============================================================================
    // HANumber - Brightness Slope (normalized to 0-100)
    // =============================================================================
    char brightSlopeID[40];
    sprintf(brightSlopeID, "%s_brightness_slope", macStr);
    brightSlopeNumber = new HANumber(brightSlopeID);
    brightSlopeNumber->setName("Brightness Slope");
    brightSlopeNumber->setIcon("mdi:brightness-6");
    brightSlopeNumber->setMin(0.0);
    brightSlopeNumber->setMax(100.0);
    brightSlopeNumber->setStep(1.0);
    brightSlopeNumber->setMode(HANumber::ModeSlider);
    brightSlopeNumber->setUnitOfMeasurement("%");
    brightSlopeNumber->onCommand(processBrightSlope);

    // =============================================================================
    // HASelect - Effect Selection
    // =============================================================================
    char effectListID[40];
    sprintf(effectListID, "%s_effect", macStr);
    effectSelect = new HASelect(effectListID);
    effectSelect->setName("Display Effect");
    effectSelect->setIcon("mdi:palette");
    effectSelect->setOptions("Wordclock;Seconds;Digital Clock;Scrolling Text;Rainbow Cycle;Rainbow;Color;Symbol");
    effectSelect->onCommand(processEffect);
    effectSelect->setState(constrain(G.prog - 1, 0, 7));

    // =============================================================================
    // HANumber - Effect Speed (normalized to 0-100)
    // =============================================================================
    char effectSpeedID[40];
    sprintf(effectSpeedID, "%s_effect_speed", macStr);
    effectSpeedNumber = new HANumber(effectSpeedID);
    effectSpeedNumber->setName("Effect Speed");
    effectSpeedNumber->setIcon("mdi:speedometer");
    effectSpeedNumber->setMin(0.0);
    effectSpeedNumber->setMax(100.0);
    effectSpeedNumber->setStep(1.0);
    effectSpeedNumber->setMode(HANumber::ModeSlider);
    effectSpeedNumber->setUnitOfMeasurement("%");
    effectSpeedNumber->onCommand(processEffectSpeed);

    // =============================================================================
    // HASensorNumber - Light Sensor (read-only)
    // =============================================================================
    char lightSensorID[40];
    sprintf(lightSensorID, "%s_light_level", macStr);
    lightSensor = new HASensorNumber(lightSensorID, HASensor::PrecisionP1);
    lightSensor->setName("Ambient Light Level");
    lightSensor->setIcon("mdi:lightbulb-on");
    lightSensor->setUnitOfMeasurement("lx");

    // Setup callbacks
    mqttClient->onConnected(onMqttConnected);
    mqttClient->onMessage(onMqttMessage);

    // Start MQTT connection
    Serial.printf("Connecting to MQTT: %s:%u\n", G.mqtt.serverAdress, G.mqtt.port);
    mqttClient->begin(G.mqtt.serverAdress, G.mqtt.port, G.mqtt.user, G.mqtt.password);
    
    mqttConnected = false;
    lastMqttReconnectAttempt = millis();
}


//------------------------------------------------------------------------------


/* Description:

This function is responsible for publishing the current state of the device
to an MQTT topic. It constructs a JSON message containing information about
the device state, such as the power state (ON or OFF), color settings, and
brightness. The constructed JSON message is then published to the MQTT
broker on a specified topic.

Input:

None
Output:

None
*/

void Mqtt::sendStats() {
    if (!mqttClient || !mqttConnected) {
        return;
    }

    Serial.println("Mqtt::sendStats()");

    // Use calibrated LUX value from clockWork
    extern ClockWork clockWork;
    float luxValue = clockWork.getLux();
    if (lightSensor != NULL) {
        lightSensor->setValue(luxValue);
    }
    
    // Update all entity states
    if (autoBrightSwitch) autoBrightSwitch->setState(G.autoBrightEnabled != 0);
    if (effectSelect) effectSelect->setState(constrain(G.prog - 1, 0, 7));
}

//------------------------------------------------------------------------------

/* Description:

This function publishes MQTT discovery messages for Home Assistant,
providing configuration details for a light entity. It constructs a JSON
payload according to Home Assistant's MQTT discovery format and
publishes it to the appropriate topic.

Input:

None
Output:

None
 */

/* Example MQTT Message
{
    "brightness": true,
    "color_mode": true,
    "supported_color_modes": [
        "hs"
    ],
    "schema": "json",
    "name": "ESP",
    "device": {
        "identifiers": [
            "ESPBuro"
        ],
        "name": "ESP",
        "sw_version": "3.3",
        "configuration_url": "http://<IP-Adress>"
    },
    "state_topic": "ESPBuro/status",
    "command_topic": "ESPBuro/cmd",
    "unique_id": "<MAC-Adress>",
    "plattform": "mqtt",
    "effect": true,
    "effect_list": [
        "Wordclock",
        "Seconds",
        "Digitalclock",
        "Scrollingtext",
        "Rainbowcycle",
        "Rainbow",
        "Color",
        "Symbol"
    ]
}
*/

// Neue Callback-Funktionen für die zusätzlichen Entitäten
void Mqtt::processAutobrightSwitch(bool state, HASwitch* sender) {
    G.autoBrightEnabled = state;
    parametersChanged = true;
    sender->setState(state);
}

void Mqtt::processBrightOffset(HANumeric number, HANumber* sender) {
    if (!number.isSet()) {
        // the reset command was send by Home Assistant
    } else {
        // Normalize from 0-100 to 0-255
        int8_t offset = constrain((int8_t)number.toInt8(), 0, 100);
        G.autoBrightOffset = map(offset, 0, 100, 0, 255);
        parametersChanged = true;
    }
    sender->setState(number);
}

void Mqtt::processBrightSlope(HANumeric number, HANumber* sender) {
    if (!number.isSet()) {
        // the reset command was send by Home Assistant
    } else {
        // Normalize from 0-100 to 0-255
        int8_t slope = constrain((int8_t)number.toInt8(), 0, 100);
        G.autoBrightSlope = map(slope, 0, 100, 0, 255);
        parametersChanged = true;
    }
    sender->setState(number);
}

void Mqtt::processEffectSpeed(HANumeric number, HANumber* sender) {
    if (!number.isSet()) {
        // the reset command was send by Home Assistant
    } else {
        int8_t speed = number.toInt8();
        G.effectSpeed = constrain(speed, 0, 10);
        parametersChanged = true;
    }
    sender->setState(number);
}

//------------------------------------------------------------------------------

/* Description:

This function is responsible for managing the MQTT client's main loop. It checks
the MQTT connection status and reinitializes the connection if necessary.
Additionally, it invokes the loop() function of the underlying MQTT client
library to handle incoming MQTT messages and maintain the connection.

Input:

None
Output:

None
*/

bool Mqtt::reconnectMqtt() {
    if (!mqttClient) return false;
    
    Serial.println("Attempting MQTT reconnection...");
    mqttClient->loop();
    
    if (mqttClient->isConnected()) {
        mqttConnected = true;
        Serial.println("MQTT reconnected successfully!");
        return true;
    }
    
    return false;
}

void Mqtt::loop() {
    if (!mqttClient) {
        return;
    }

    // Handle MQTT loop
    mqttClient->loop();

    // Update connection status
    bool currentlyConnected = mqttClient->isConnected();
    if (currentlyConnected != mqttConnected) {
        mqttConnected = currentlyConnected;
        if (mqttConnected) {
            Serial.println("MQTT: Connected!");
        } else {
            Serial.println("MQTT: Disconnected!");
        }
    }

    // Attempt reconnection if needed
    if (!mqttConnected) {
        unsigned long currentMillis = millis();
        if (currentMillis - lastMqttReconnectAttempt >= MQTT_RECONNECT_INTERVAL) {
            lastMqttReconnectAttempt = currentMillis;
            reconnectMqtt();
        }
    }

    // Send statistics periodically (every 10 seconds)
    unsigned long currentMillis_Stats = millis();
    if (currentMillis_Stats - previousMillis_Stats >= 10000) {
        previousMillis_Stats = currentMillis_Stats;
        sendStats();
    }
}
