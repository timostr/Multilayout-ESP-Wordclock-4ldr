#pragma once

#include <ArduinoJson.h>
#include <ArduinoHA.h>

class Mqtt {
private:
    // HA Entities - member variables to prevent memory leaks
    HAMqtt* mqttClient;
    
    HALight* matrixLight;
    HASwitch* autoBrightSwitch;
    HASelect* effectSelect;
    HANumber* brightSlopeNumber;
    HANumber* brightOffsetNumber;
    HANumber* effectSpeedNumber;
    HASensorNumber* lightSensor;
    
    // Connection management
    unsigned long lastMqttReconnectAttempt;
    bool mqttConnected;
    
    // Callback handlers
    void reInit();
    bool reconnectMqtt();
    
    static void processState(bool state, HALight *sender);
    static void processEffect(int8_t index, HASelect* sender);
    static void processScrollingTextSpeed(HANumeric number, HANumber* sender);
    static void processScrollingText(const char* text);
    static void processColor(HALight::RGBColor color, HALight *sender);
    static void processBrightness(uint8_t brightness, HALight *sender);
    static void processAutobrightSwitch(bool state, HASwitch* sender);
    static void processBrightOffset(HANumeric number, HANumber* sender);
    static void processBrightSlope(HANumeric number, HANumber* sender);
    static void processEffectSpeed(HANumeric number, HANumber* sender);
    
    static void onMqttConnected();
    static void onMqttMessage(const char *topic, const uint8_t *payload, uint16_t length);

public:
    Mqtt();
    ~Mqtt();

    void setup();
    void loop();
    void sendStats();
    
    // Getters for global access
    HAMqtt* getMqttClient() const { return mqttClient; }
    bool isConnected() const { return mqttConnected; }
};

// Globale Instanz
extern Mqtt* mqttInstance;
