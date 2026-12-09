#ifndef COCKTAIL_FRAME_FRAME_H
#define COCKTAIL_FRAME_FRAME_H

#include <stdint.h>

namespace frame {
  void setup();
  void loop();

  void onStatus(bool value);
  void onBlinkCandle();
  void onTick();
  void onButton(bool state);
  void onPanicButton(bool state);
  void onCheckCoinPulse(bool state);
  void onCoinPulse();
  bool checkButton(uint8_t pin, bool& state);
  bool deductBalance(uint32_t price);
  void exchangeCredits();
  void checkMaglock();

  void setValve(bool active);
  void setPump(bool active);
  void setMaglock(bool active);

  void printCredits();
} // frame

#endif //COCKTAIL_FRAME_FRAME_H
