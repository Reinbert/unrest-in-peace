#include "Frame.h"
#include <Arduino.h>
#include <Timer.h>
#include <Wire.h>

#define FRAME_TIME (20)               // FPS = 1000 / FRAME_TIME
#define BUTTON_TIMEOUT (100)          // 100ms
#define BLINK_TIME_DEFAULT (500)      // 2 different blink times depending on dispensing status
#define BLINK_TIME_DISPENSING (200)
#define BLINK_TIME_CANDLE (200)       // Candle blinks during coin counting.

#define USE_INTERRUPT (1)             // 1 = use interrupt, 0 = use timer
#define USE_STATUS_LED_AS_CANDLE (1)  // For checking the candle behavior on Arduino Led ;)
#define COIN_PULSE_CHECK_TIME (5)     // Short checking interval while we're expecting a pulse
#define COIN_PULSE_CHECK_TIMEOUT (30) // Longer checking timeout after we detected a pulse
#define COIN_PULSE_TIMEOUT (200)      // Timeout after pulse was discovered

#define PIN_STATUS_LED (13)           // Also available as LED_BUILTIN
#define PIN_PUMP (11)                 // Relays for vending
#define PIN_VALVE (12)                // -||-
#define PIN_MAGLOCK (10)              // -||-
#define PIN_CANDLE_LED (8)            // Displays status of machine to customers. OFF = idle, ON = ready, blinking = counting.

#define PIN_BUTTON (4)                // Button 'up' starts dispensing if there's enough money in 'balance' (or COCKTAIL_PRICE is undefined).
#define PIN_COIN_PULSE (2)            // A pulse occurred, if pin switches from HIGH to LOW.
#define PIN_REED_SWITCH (3)           // Reed switch detects close state of door.

#define COCKTAIL_PRICE (400)          // The initial cents users have to pay to start the machine.
#define COCKTAIL_CREDIT_PRICE (100)   // Price of a single credit in cent.
#define COIN_PULSE_VALUE (10)         // Each pulse from the coin acceptor is worth that many cents.

namespace frame {
  uint32_t statusBlinkTime = BLINK_TIME_DEFAULT;
  uint32_t choreography = 0;

  volatile uint32_t balance = 0;     // $$$
  volatile uint32_t pulseTime = 0;   // The timestamp, the last coin impulse was received.
  int8_t credits = 0;
  bool valveActive = false;
  bool pumpActive = false;
  bool counting = false;
  bool candleBlink = false;

  // Static Functions
  // ---------------------------------------------------------------------------------------------------------------------------

  void setupPins() {
    pinMode(PIN_STATUS_LED, OUTPUT);
    pinMode(PIN_PUMP, OUTPUT);
    pinMode(PIN_VALVE, OUTPUT);
    pinMode(PIN_MAGLOCK, OUTPUT);
    pinMode(PIN_CANDLE_LED, OUTPUT);
    pinMode(PIN_BUTTON, INPUT_PULLUP);
    pinMode(PIN_REED_SWITCH, INPUT_PULLUP);

    onStatus(true);
    setValve(false);
    setPump(false);
    digitalWrite(PIN_CANDLE_LED, LOW);
  }

  void setupSerial() {
    Serial.begin(115200);
    Serial.println(F("\nUnrest In Peace - Roboexotica 2026"));
  }

  void setupInterrupts() {
#if COCKTAIL_PRICE && USE_INTERRUPT
    // Removed, because Arduino Uno doesn't have any spare interrupt pins left. (Because pins 2 & 3 are occupied by EL Escudo header.)
    attachInterrupt(digitalPinToInterrupt(PIN_COIN_PULSE), onCoinPulse, FALLING);
#endif
  }

  void setupTimers() {
    Timer.setInterval(onTick, FRAME_TIME, -1, 100);
    Timer.setInterval(onBlinkCandle, BLINK_TIME_CANDLE);
#if COCKTAIL_PRICE && !USE_INTERRUPT
    // Start coin pulse checking if COCKTAIL_PRICE (and therefore monetization) is set.
    Timer.setTimeout(reinterpret_cast<TimerCallback1>(onCheckCoinPulse), (uintptr_t)true, COIN_PULSE_CHECK_TIME);
#endif
  }

  void setup() {
    setupPins();
    setupSerial();
    setupInterrupts();
    setupTimers();
  }

  // Forward loop to Timer, which in turn calls 'onTick' every FRAME_TIME milliseconds.
  void loop() {
    Timer.loop();
  }

  // Frame functions
  // ---------------------------------------------------------------------------------------------------------------------------

  /**
   * Blink off and on for the 'statusBlinkTime'.
   */
  void onStatus(bool value) {
    digitalWrite(PIN_STATUS_LED, value);
#if not USE_STATUS_LED_AS_CANDLE
    Timer.setTimeout(reinterpret_cast<TimerCallback1>(onStatus), (uintptr_t)(!value), statusBlinkTime);
#endif
  }

  /**
   * Displays status of machine to customers.
   * OFF = idle, ON = ready or dispensing, blinking = counting.
   */
  void onBlinkCandle() {
    candleBlink = !candleBlink;
    bool active = valveActive || credits || (counting && candleBlink);
    digitalWrite(PIN_CANDLE_LED, active);
#if USE_STATUS_LED_AS_CANDLE
    digitalWrite(PIN_STATUS_LED, active);
#endif
  }

  /**
   * "loop" function is called every FRAME_TIME milliseconds.
   */
  void onTick() {
    const uint32_t now = millis();

    // Check if a change in button state occurred and call 'onButton' with the result.
    bool state;
    if (checkButton(PIN_BUTTON, state)) {
      onButton(state);
    }

    // While counting, we wait for it to timeout.
    if (counting && pulseTime + COIN_PULSE_TIMEOUT < now) {
      pulseTime = 0;
      counting = false;
      exchangeCredits();
      printCredits();
    } else if (!counting && pulseTime) {
      // Else, we check if pulseTime is set and enable counting.
      counting = true;
      // Serial.println(F("counting: true"));
    }
  }

  /**
   * Button changed state to 'state'.
   */
  void onButton(bool state) {
    // 'state' == HIGH -> button up
    if (state) {
      // Start dispensing if button state switches to HIGH, we're not dispensing already and have at least 1 credit.
      if (!valveActive && credits) {
        credits--;
        printCredits();
        setValve(true);
        setPump(true);
        Timer.setTimeout(reinterpret_cast<TimerCallback1>(setPump), (uintptr_t)false, 1000);
        Timer.setTimeout(reinterpret_cast<TimerCallback1>(setValve), (uintptr_t)false, 2000);
      }
    } else {
      // Do stuff on button down
    }
  }

  /**
   * Checks coin pulse pin repeatedly. Param state defines whether we're expecting a signal or are in cooldown.
   * This function is an alternative to using an interrupt.
   */
  void onCheckCoinPulse(bool state) {
    // If pin is low, we detected a coin pulse.
    bool value = digitalRead(PIN_COIN_PULSE);
    if (!value) {
      // If we're waiting for this pulse, call `onCoinPulse()` and set cooldown timeout.
      if (state) {
        onCoinPulse();
        Timer.setTimeout(reinterpret_cast<TimerCallback1>(onCheckCoinPulse), (uintptr_t)false, COIN_PULSE_CHECK_TIMEOUT);
        return;
      }
      // Else, the pin is low, but we're not waiting for it -> We need to adjust the timing.
      // Either by setting the coin acceptor's speed setting to FAST, or by increasing the cooldown period.
      Serial.println(F("Timing error! After the cool down period, the coin pulse pin is still LOW. Adjust COIN_PULSE_CHECK_TIMEOUT."));
    }
    // Check pin again after COIN_PULSE_CHECK_TIME.
    Timer.setTimeout(reinterpret_cast<TimerCallback1>(onCheckCoinPulse), (uintptr_t)true, COIN_PULSE_CHECK_TIME);
  }

  /**
   * Called by interrupt handler or by `onCheckCoinPulse()` when a coin pulse is detected.
   */
  void onCoinPulse() {
    balance += COIN_PULSE_VALUE;
    pulseTime = millis();
  }

  /**
   * Checks if the 'pin' changed state and returns 'true' in that case.
   * 'state' will hold the new pin state, but only if a change has been detected.
   */
  bool checkButton(uint8_t pin, bool& state) {
    // Store static button properties.
    static uint32_t buttonTimeout = 0;
    static bool buttonState = HIGH;

    uint32_t now = millis();

    // If button is still on timeout, return "no change" (false).
    if (buttonTimeout > now) {
      return false;
    }

    state = digitalRead(pin);

    // If there is no change, return false.
    if (state == buttonState) {
      return false;
    }

    // Button state has changed. Store the new button state and set a timeout.
    buttonState = state;
    buttonTimeout = now + BUTTON_TIMEOUT;
    return true;
  }

  /**
   * Try to deduct 'price' from balance and return outcome.
   */
  bool deductBalance(uint32_t price) {
    // Hopefully, this will not interfere with the interrupt increasing the balance.
    bool value = balance >= price;
    if (value && price) {
      balance -= price;
    }
    return value;
  }

  /**
   * Exchange balance for credits.
   */
  void exchangeCredits() {
    // If there are credits already, deduct smaller credit price.
    // Customers can add single credits, if they purchased a full cocktail already.
    if (credits > 0 && deductBalance(COCKTAIL_CREDIT_PRICE)) {
      credits++;
    }

    // Else, customers need to pay the full price to get credits, but get more of them.
    if (deductBalance(COCKTAIL_PRICE)) {
      credits += COCKTAIL_PRICE / COCKTAIL_CREDIT_PRICE;
    }
  }

  // Setters
  // ---------------------------------------------------------------------------------------------------------------------------

  void setValve(bool active) {
    valveActive = active;
    digitalWrite(PIN_VALVE, !active);   // Relays are active low
    statusBlinkTime = active ? BLINK_TIME_DISPENSING : BLINK_TIME_DEFAULT;
    Serial.print(F("Valve: "));
    Serial.println(active ? F("start") : F("end"));
  }

  void setPump(bool active) {
    pumpActive = active;
    digitalWrite(PIN_PUMP, !active);   // Relays are active low
    Serial.print(F("Pump: "));
    Serial.println(active ? F("start") : F("end"));
  }

  void printCredits() {
    Serial.print(F("Credits: "));
    Serial.print(credits);
    Serial.print(F(", Balance: "));
    Serial.print(balance);
    Serial.print(F(", Price: "));
    Serial.print(COCKTAIL_CREDIT_PRICE);
    Serial.print(F(" / "));
    Serial.println(COCKTAIL_PRICE);
  }
} // frame
