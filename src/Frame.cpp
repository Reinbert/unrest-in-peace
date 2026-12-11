#include "Frame.h"
#include <Arduino.h>
#include <Timer.h>
#include <Wire.h>
#include <util/atomic.h>

#define USE_INTERRUPT (1)             // 1 = use interrupt, 0 = use timer.
#define USE_STATUS_LED_AS_CANDLE (1)  // For checking the candle behavior on Arduino Led. ;)
#define IGNORE_REED_SWITCH (0)        // If reed switch is ignored, cocktail can be dispensed with open hatch.

#define FRAME_TIME (20)               // FPS = 1000 / FRAME_TIME
#define BUTTON_TIMEOUT (100)          // 100ms
#define BLINK_TIME_DEFAULT (500)      // 2 different blink times depending on dispensing status.
#define BLINK_TIME_DISPENSING (200)
#define BLINK_TIME_CANDLE (200)       // Candle blinks during coin counting.

#define PUMP_TIME (3000)              // Adjust amount of liquid to dispense.
#define VALVE_TIME (PUMP_TIME + 1000) // Let valve open for a bit longer than pump.
#define MAGLOCK_TIME (VALVE_TIME)     // Open maglock at that time.

#define COIN_PULSE_SETUP_DELAY (3000) // Delay coin pulse checking.
#define COIN_PULSE_CHECK_TIME (5)     // Short checking interval while we're expecting a pulse.
#define COIN_PULSE_CHECK_TIMEOUT (30) // Longer checking timeout after we detected a pulse.
#define COIN_PULSE_TIMEOUT (200)      // Timeout after pulse was discovered.
#define COIN_PULSE_MIN_GAP (25)       // Minimum time between two valid pulses. Anything faster is noise.
#define MAGLOCK_SETTLE_TIME (50)      // Blind out the coin pulse line while the maglock relay is switching.
#define MAX_CREDITS (99)              // Upper clamp to prevent overflow of 'credits'.

#define COCKTAIL_PRICE (400)          // The initial cents users have to pay to start the machine.
#define COCKTAIL_CREDIT_PRICE (100)   // Price of a single credit in cent.
#define COIN_PULSE_VALUE (10)         // Each pulse from the coin acceptor is worth that many cents.

// Output pins
#define PIN_PUMP (5)                  // Relays for vending.
#define PIN_VALVE (6)                 // -||-
#define PIN_MAGLOCK (7)               // -||-
#define PIN_CANDLE_LED (12)           // Displays status of machine to customers. OFF = idle, ON = ready, blinking = counting.
#define PIN_STATUS_LED (13)           // Also available as LED_BUILTIN.

// Input pins
#define PIN_COIN_PULSE (2)            // A pulse occurred, if pin switches from HIGH to LOW.
#define PIN_BUTTON (4)                // Button 'up' starts dispensing if there's enough credit.
#define PIN_PANIC_BUTTON (10)         // Button 'down' stops everything immediately.
#define PIN_REED_SWITCH (11)          // Reed switch detects close state of door.


namespace frame {
  uint32_t statusBlinkTime = BLINK_TIME_DEFAULT;

  bool buttonStates[NUM_DIGITAL_PINS] = {};
  uint32_t buttonTimeouts[NUM_DIGITAL_PINS] = {};

  volatile uint32_t balance = 0;     // $$$
  volatile uint32_t pulseTime = 0;   // The timestamp, the last coin impulse was received.
  int8_t credits = 0;
  bool valveActive = false;
  bool pumpActive = false;
  bool maglockActive = false;
  bool panicActive = false;
  bool reedActive = false;
  bool counting = false;
  bool candleBlink = false;

  // Static Functions
  // ---------------------------------------------------------------------------------------------------------------------------

  void setupPins() {
    for (bool& buttonState : buttonStates) {
      buttonState = true;
    }

    pinMode(PIN_STATUS_LED, OUTPUT);
    pinMode(PIN_PUMP, OUTPUT);
    pinMode(PIN_VALVE, OUTPUT);
    pinMode(PIN_MAGLOCK, OUTPUT);
    pinMode(PIN_CANDLE_LED, OUTPUT);
    pinMode(PIN_COIN_PULSE, INPUT_PULLUP);
    pinMode(PIN_BUTTON, INPUT_PULLUP);
    pinMode(PIN_PANIC_BUTTON, INPUT_PULLUP);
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

  void setupCoinPulse() {
#if COCKTAIL_PRICE
#if USE_INTERRUPT
    pinMode(PIN_COIN_PULSE, INPUT_PULLUP);
    attachCoinPulseInterrupt();
#else
    pinMode(PIN_COIN_PULSE, INPUT_PULLUP);
    Timer.setTimeout(onCheckCoinPulseT, (uintptr_t)true, COIN_PULSE_CHECK_TIME);
#endif
#endif
  }

  void setupTimers() {
    Timer.setInterval(onTick, FRAME_TIME, -1, 100);
    Timer.setInterval(onBlinkCandle, BLINK_TIME_CANDLE);
  }

  void setup() {
    setupPins();
    setupSerial();
    setupCoinPulse();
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
    Timer.setTimeout(onStatusT, (uintptr_t)(!value), statusBlinkTime);
#endif
  }

  /**
   * Displays status of machine to customers.
   * OFF = idle, ON = ready or dispensing, blinking = counting.
   */
  void onBlinkCandle() {
    candleBlink = !candleBlink;
    bool active = !panicActive && (valveActive || credits || (counting && candleBlink));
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

    // Check if a change in button state occurred and react to it.
    bool state;
    if (checkButton(PIN_PANIC_BUTTON, state)) {
      onPanicButton(state);
    }

    if (checkButton(PIN_BUTTON, state)) {
      onButton(state);
    }

    if (checkButton(PIN_REED_SWITCH, state)) {
      reedActive = !state;  // Active low.
      Serial.print(F("Hatch: "));
      Serial.println(reedActive ? F("closed") : F("open"));
    }

    // Read the volatile timestamp atomically, it is written by the interrupt.
    uint32_t lastPulse;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
      lastPulse = pulseTime;
    }

    // While counting, we wait for it to timeout.
    if (counting && lastPulse + COIN_PULSE_TIMEOUT < now) {
      // Only clear it if no new pulse arrived in the meantime, otherwise that coin would be lost.
      bool cleared;
      ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
        cleared = pulseTime == lastPulse;
        if (cleared) {
          pulseTime = 0;
        }
      }
      if (cleared) {
        counting = false;
        exchangeCredits();
        printCredits();
      }
    } else if (!counting && lastPulse) {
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
      // Upon button release, start dispensing if:
      // We're not dispensing already, panic button isn't pressed, reed switch is closed and have at least 1 credit.
      if (!valveActive && !panicActive && (IGNORE_REED_SWITCH || reedActive || maglockActive) && credits) {
        credits--;
        printCredits();
        setValve(true);
        setPump(true);
        setMaglock(true);
        Timer.setTimeout(setPumpT, (uintptr_t)false, PUMP_TIME);
        Timer.setTimeout(setValveT, (uintptr_t)false, VALVE_TIME);
        Timer.setTimeout(checkMaglock, MAGLOCK_TIME);
      } else {
        Serial.print(F("Start dispensing failed. Credits: "));
        Serial.print(credits);
        Serial.print(F(">0, Valve: "));
        Serial.print(valveActive);
        Serial.print(F("/0, Panic: "));
        Serial.print(panicActive);
        Serial.print(F("/0, Reed Switch: "));
        Serial.print(IGNORE_REED_SWITCH || reedActive);
        Serial.println(F("/1"));
      }
    } else {
      // Do stuff on button down
    }
  }

  /**
   * User pressed the panic button. Shut down magnets, pumps and valve.
   */
  void onPanicButton(bool state) {
    panicActive = !state; // Active low

    // Button down
    if (state) {
      Serial.println(F("Panic button released"));
    } else {
      setPump(false);
      setValve(false);
      setMaglock(false);
      Serial.println(F("Panic button pressed"));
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
        Timer.setTimeout(onCheckCoinPulseT, (uintptr_t)false, COIN_PULSE_CHECK_TIMEOUT);
        return;
      }
      // Else, the pin is low, but we're not waiting for it -> We need to adjust the timing.
      // Either by setting the coin acceptor's speed setting to FAST, or by increasing the cooldown period.
      Serial.println(F("Timing error! After the cool down period, the coin pulse pin is still LOW. Adjust COIN_PULSE_CHECK_TIMEOUT."));
    }
    // Check pin again after COIN_PULSE_CHECK_TIME.
    Timer.setTimeout(onCheckCoinPulseT, (uintptr_t)true, COIN_PULSE_CHECK_TIME);
  }

  /**
   * Called by interrupt handler or by `onCheckCoinPulse()` when a coin pulse is detected.
   */
  void onCoinPulse() {
    const uint32_t now = millis();

    // Ignore everything during start up.
    if (now < COIN_PULSE_SETUP_DELAY) {
      return;
    }

#if USE_INTERRUPT
    // Read pin again. A real coin pulse holds the line low for >= 20ms. A spike is already gone again.
    if (digitalRead(PIN_COIN_PULSE)) {
      return;
    }
#endif

    // Debounce: pulses arriving faster than COIN_PULSE_MIN_GAP are noise (e.g. from switching the maglock).
    if (pulseTime && now - pulseTime < COIN_PULSE_MIN_GAP) {
      return;
    }

    balance += COIN_PULSE_VALUE;
    pulseTime = now;
  }

  /**
   * Checks if the 'pin' changed state and returns 'true' in that case.
   * 'state' will hold the new pin state, but only if a change has been detected.
   */
  bool checkButton(uint8_t pin, bool& state) {
    uint32_t now = millis();

    // If button is still on timeout, return "no change" (false).
    if (buttonTimeouts[pin] > now) {
      return false;
    }

    state = digitalRead(pin);

    // If there is no change, return false.
    if (state == buttonStates[pin]) {
      return false;
    }

    // Button state has changed. Store the new button state and set a timeout.
    buttonStates[pin] = state;
    buttonTimeouts[pin] = now + BUTTON_TIMEOUT;
    return true;
  }

  /**
   * Try to deduct 'price' from balance and return outcome.
   */
  bool deductBalance(uint32_t price) {
    // 'balance' is 32 bit and modified by the interrupt, so read-modify-write has to be atomic.
    bool value;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
      value = balance >= price;
      if (value && price) {
        balance -= price;
      }
    }
    return value;
  }

  /**
   * Exchange balance for credits.
   */
  void exchangeCredits() {
    // Initially, customers need to pay the full price to get credits, but get more of them.
    while (credits < MAX_CREDITS && deductBalance(COCKTAIL_PRICE)) {
      credits += COCKTAIL_PRICE / COCKTAIL_CREDIT_PRICE;
    }

    // If there are credits already, accept smaller credit price too.
    while (credits > 0 && credits < MAX_CREDITS && deductBalance(COCKTAIL_CREDIT_PRICE)) {
      credits++;
    }

    // Never let 'credits' overflow into negative values.
    if (credits > MAX_CREDITS) {
      credits = MAX_CREDITS;
    }
  }


  /**
  * Open maglock if user drank all the credits.
  */
  void checkMaglock() {
    if (!credits) {
      setMaglock(false);
    }
  }

  // Setters
  // ---------------------------------------------------------------------------------------------------------------------------

  void setValve(bool active) {
    valveActive = active;
    digitalWrite(PIN_VALVE, active);   // Mosfets are active high.
    statusBlinkTime = active ? BLINK_TIME_DISPENSING : BLINK_TIME_DEFAULT;
    Serial.print(F("Valve: "));
    Serial.println(active ? F("start") : F("end"));
  }

  void setPump(bool active) {
    pumpActive = active;
    digitalWrite(PIN_PUMP, active);   // Mosfets are active high.
    Serial.print(F("Pump: "));
    Serial.println(active ? F("start") : F("end"));
  }

  void setMaglock(bool active) {
#if USE_INTERRUPT && COCKTAIL_PRICE
    // Switching the maglock induces noise on the coin pulse line, so ignore it while the relay settles.
    detachInterrupt(digitalPinToInterrupt(PIN_COIN_PULSE));
    Timer.setTimeout(attachCoinPulseInterrupt, MAGLOCK_SETTLE_TIME);
#endif
    maglockActive = active;
    digitalWrite(PIN_MAGLOCK, active);   // Mosfets are active high.
    Serial.print(F("Maglock: "));
    Serial.println(active ? F("start") : F("end"));
  }

  void attachCoinPulseInterrupt() {
#if USE_INTERRUPT && COCKTAIL_PRICE
    attachInterrupt(digitalPinToInterrupt(PIN_COIN_PULSE), onCoinPulse, FALLING);
#endif
  }

  // Timer compatible wrappers.
  void onStatusT(uintptr_t value) {
    onStatus((bool)value);
  }

  void onCheckCoinPulseT(uintptr_t state) {
    onCheckCoinPulse((bool)state);
  }

  void setValveT(uintptr_t active) {
    setValve((bool)active);
  }

  void setPumpT(uintptr_t active) {
    setPump((bool)active);
  }

  void printCredits() {
    Serial.print(F("Credits: "));
    Serial.print(credits);
    uint32_t currentBalance;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) {
      currentBalance = balance;
    }
    Serial.print(F(", Balance: "));
    Serial.print(currentBalance);
    Serial.print(F(", Price: "));
    Serial.print(COCKTAIL_CREDIT_PRICE);
    Serial.print(F(" / "));
    Serial.println(COCKTAIL_PRICE);
  }
} // frame
