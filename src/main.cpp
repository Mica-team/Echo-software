#include <Arduino.h>
#include "BluetoothManager.h"
#include "ServoManager.h"
#include "FaceManager.h"
#include "OTAManager.h"
// ESP32 DevKit onboard blue LED is normally connected to GPIO 2.
#ifndef ECHO_BLUE_LED_PIN
#define ECHO_BLUE_LED_PIN 2
#endif
void setup()
{
    Serial.begin(115200);
    
    bluetoothSetup();
    delay(500);
    servoSetup();
    faceSetup();
    otaSetup();
}

void loop()
}

void loop()
{
    bluetoothLoop();
    otaLoop();

    if (command == "LEFT")
    {
        servoLeft();
        command = "";
    }
    else if (command == "RIGHT")
    {
        servoRight();
        command = "";
    }
    else if (command == "CENTER")
    {
        servoCenter();
        command = "";
    }
    else if (command == "HAPPY")
    {
        happyFace();
        command = "";
    }
    else if (command == "IDLE")
    {
        idleFace();
        command = "";
    }
    else if (command == "SLEEP")
    {
        sleepFace();
        command = "";
    }

       delay(20);
}
