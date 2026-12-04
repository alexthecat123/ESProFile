//*************************************************************************************************************
//* ESProFile - A powerful ESP32-based emulator and diagnostic tool for the ProFile family of hard drives.    *
//* By: Alex Anderson-McLeod                                                                                  *
//* Email address: alexelectronicsguy@gmail.com                                                               *
//*************************************************************************************************************

// ******** Changelog ********
// 2/22/2025 - Inlined a few functions to improve performance during ProFile comms.
// 4/19/2026 - Added support for pin definition header files to allow easy customization of ESProFile for different board layouts, and used this to create the LisaFPGA variant of ESProFile. Also cached the ProFile read/write routines to make them fast enough for LisaFPGA's 75MHz DOTCK mode.
// 12/3/2026 - Updated the LED-setting routines to be significantly faster than before, so that certain revisions of the parallel card don't time out waiting for us

#include <Arduino.h> // Include the necessary libraries
#include <SPI.h>
#include "SdFat.h"
#include "sdios.h"
#include "EEPROM.h"

// Include this pin definition file for a standard ESP32-based ESProFile board
#if defined(CONFIG_IDF_TARGET_ESP32)
  #include "PinDefs_ESProFile.h"
// But include this one instead on an ESP32-S3 based ESProFile (like the one built into the LisaFPGA board)
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  #include "PinDefs_LisaFPGA.h"
#endif

// The entire purpose of this file is to pick whether we want to run ESProFile_Diagnostic.ino or ESProFile_Emulator.ino
void setup(){
  pinMode(switch_pin, INPUT); // Set the switch pin to an input
  bool switchState = digitalRead(switch_pin); // Read its state
  pinMode(red_led, OUTPUT); // Set the red LED to an output
  pinMode(green_led, OUTPUT); // And the green LED too
  initLEDRegs(); // Initialize the LED registers so that we can control the LEDs quickly
  Serial.begin(115200); // Start serial comms
  // Make sure that serial doesn't block if nothing is reading from the other end
  // Only run this line if we're running on an S3; the stock ESP32 doesn't have built in USB and so the compiler will give an error on this line
  #if defined(CONFIG_IDF_TARGET_ESP32S3)
      Serial.setTxTimeoutMs(0);
  #endif
  clearScreen(); // Clear the screen
  setLEDColor(1, 0); // Make the LED red to show that ESProFile is initializing
  if(switchState == 1){ // If the switch is in the diagnostic position, boot into diagnostic mode
    Serial.println("ESProFile is booting into diagnostic mode...");
    delay(2000);
    diagSetup(); // Equivalents of void setup() and void loop() for the diagnostic mode
    diagLoop();
  }
  else{ // Otherwise, boot into emulation mode
    Serial.println("ESProFile is booting into emulation mode...");
    delay(2000);
    emulatorSetup(); // Equivalents of void setup() and void loop() for the emulation mode
    emulatorOuterLoop();
  }
}

// We have a while(1) here because the emulatorLoop will return on errors, in which case we just want to call it again
void emulatorOuterLoop(){
  while(1){
    emulatorLoop();
  }
}

void loop(){
  vTaskDelete(NULL);
  // We don't need to do anything here
}

// The following are helper functions that are used in both ESProFile_Diagnostic.ino and ESProFile_Emulator.ino

// Clears the screen by sending the ANSI escape codes for clearing the screen and moving the cursor to the top-left
void clearScreen(){
  Serial.write(27);
  Serial.print("[2J");
  Serial.write(27);
  Serial.print("[H");
}

// This function sets up both the red and green sub-LEDs with fixed analogWrite() duty cycles and then uses the GPIO regs to disconnect the LEDC from the pins
// Apparently in the latest ESP32 Arduino core, analogWrite() takes a full PWM period to set the duty cycle, which is way too slow to call from the emulator code
// It breaks on the parallel card since its timeout is so short that it can't even wait a full PWM period for the analogWrite to return
// So instead of calling analogWrite every time we set the LED color, we call it once for red and once for green to set the LEDC duty cycle
// And then we use the GPIO_FUNCn_OUT_SEL_CFG_REG to disconnect the LEDC from the pins and tie them to a fixed 0
// Then, to turn on the LED, we just reconnect the LEDC to the pin, and to turn it off, we disconnect it again
// And this is near-instantaneous, so we can call it from the emulator code just fine
// Thanks to Tim O'Connor for spotting this issue
// We'll store the original values of the GPIO_FUNCn_OUT_SEL_CFG_REG for red and green in redFuncReg and greenFuncReg
uint32_t redFuncReg = 0;
uint32_t greenFuncReg = 0;
inline void initLEDRegs() {
  // Start by setting the LEDC duty cycle for red and green to the desired values
  // They can't be full brightness because that would be blinding
  analogWrite(red_led, red_pwm_duty);
  analogWrite(green_led, green_pwm_duty);
  // Now read the current value of the GPIO_FUNCn_OUT_SEL_CFG_REG for red so that we can see what LEDC channel it's using
  redFuncReg = REG_READ(RED_OUT_SEL_CFG_REG);
  greenFuncReg = REG_READ(GREEN_OUT_SEL_CFG_REG); // And do the same for green
  // Next, set up the GPIO registers for these pins to hard-code them to a fixed 0
  REG_WRITE(RED_W1TC_REG, 1 << red); // Set the red pin to 0
  REG_WRITE(GREEN_W1TC_REG, 1 << green); // And green too
  // Now enable both pins as outputs
  REG_WRITE(RED_ENABLE_W1TS_REG, 1 << red);
  REG_WRITE(GREEN_ENABLE_W1TS_REG, 1 << green);
  // And finally, disconnect the LEDC from the pins by setting the GPIO_FUNCn_OUT_SEL_CFG_REG for each pin to the proper value for GPIO out
  REG_WRITE(RED_OUT_SEL_CFG_REG, 0x4FF); // Set bit 10 to use the GPIO_ENABLE_REG for output enable, and set bits [8:0] to 0xFF to use the GPIO_OUT_REG for output data
  REG_WRITE(GREEN_OUT_SEL_CFG_REG, 0x4FF); // Do the same for green
}

// Sets the red and green sub-LEDs to the specified values
inline __attribute__((__always_inline__)) void setLEDColor(bool r, bool g){
  // Set red if r is 1, clear it if r is 0
  if(r == 1){
    REG_WRITE(RED_OUT_SEL_CFG_REG, redFuncReg); // If r is 1, reconnect the LEDC to the pin to turn the red LED on
  }
  else if(r == 0){
    REG_WRITE(RED_OUT_SEL_CFG_REG, 0x4FF); // Otherwise, disconnect the LEDC from the pin and reconnect the always-zero GPIO_OUT_REG to turn the red LED off
  }
  // And same for green
  if(g == 1){
    REG_WRITE(GREEN_OUT_SEL_CFG_REG, greenFuncReg);
  }
  else if (g == 0){
    REG_WRITE(GREEN_OUT_SEL_CFG_REG, 0x4FF);
  }
}

// Sets the direction of the parallel bus
inline __attribute__((__always_inline__)) void setParallelDir(bool dir){
  if(dir == 0){ // Set to an input if dir is 0
    REG_WRITE(BUS_ENABLE_W1TC_REG, 0b11111111 << busOffset);
  }
  else if(dir == 1){ // And an output if dir is 1
    REG_WRITE(BUS_ENABLE_W1TS_REG, 0b11111111 << busOffset);
  }
}

// A user-friendly way to send data over the bus in less time-sensitive situations
inline __attribute__((__always_inline__)) void sendData(uint8_t parallelBits){
  REG_WRITE(BUS_W1TS_REG, parallelBits << busOffset); // Write W1TS with the data to set all the bits that need to be set
  REG_WRITE(BUS_W1TC_REG, ((byte)~parallelBits << busOffset)); // Write W1TC with the inverted data to clear all the bits that need to be cleared
}

// A user-friendly way to receive data over the bus in less time-sensitive situations
inline __attribute__((__always_inline__)) uint8_t receiveData(){
  return REG_READ(BUS_IN_REG) >> busOffset; // Return the 8-bit value on the bus
}

// Prints a byte in hex without a space following it
inline __attribute__((__always_inline__)) void printDataNoSpace(uint8_t data){
  Serial.print(data >> 4, HEX); // Print the high nibble
  Serial.print(data & 0x0F, HEX); // And the low nibble
}