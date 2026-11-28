#pragma once
#include <stdint.h>
namespace December {
// Pure calendar policy, independent of rendering and persistent clock.
constexpr bool dateAllows(int month,int day,bool guessed,uint8_t boots){return month==11 && day>=1 && day<=26 && (!guessed || boots<=7);}
static_assert(dateAllows(11,1,false,0),"December start");
static_assert(dateAllows(11,26,true,7),"last trusted day");
static_assert(!dateAllows(11,27,false,0),"December end");
static_assert(!dateAllows(10,30,false,0),"November off");
static_assert(!dateAllows(11,1,true,8),"guessed limit");
}
#if defined(FREENOVE35_N)
class TFT_eSPI;
class DetectionEngine;
namespace December {
bool active(uint32_t now);void setForce(uint8_t mode);uint8_t force();
void observe(const DetectionEngine&,uint32_t,bool);
void back(TFT_eSPI&,uint32_t,int,int,int);void front(TFT_eSPI&,uint32_t,int,int,int);
void hat(TFT_eSPI&,int,int,uint32_t,float);
enum class CardHit:uint8_t{NONE,CARD,OFF,KEEP};
bool cardWanted(uint32_t);void cardDraw(TFT_eSPI&,uint32_t,int,int);
CardHit cardHit(int,int,int,int);void cardAnswer(bool);
}
#endif
