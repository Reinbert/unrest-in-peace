#ifndef COCKTAIL_FRAME_FRAME_H
#define COCKTAIL_FRAME_FRAME_H

#include <stdint.h>

namespace frame {

    void setup();
    void loop();

    void onStatus(bool value);
    void onTick();
    void onButton(bool state);
    void onCheckCoinPulse(bool state);
    void onCoinPulse();
    bool checkButton(uint8_t pin, bool &state);
    bool checkBalance();
    bool deductBalance();

    void setDispensing(bool active);
    void setPumping(bool active);
    void setAllChannels(bool active);
    void setDispenseEffect(bool active);

} // frame

#endif //COCKTAIL_FRAME_FRAME_H
