#include <TFT_eSPI.h>
#include <esp_partition.h>

TFT_eSPI tft = TFT_eSPI();

// ========================================
// 1. PSRAM SPRITE STORAGE
// ========================================
// 8 frames * 32x32 pixels * 2 bytes = 16384 bytes
const int SPRITE_SHEET_SIZE = 16384;
uint8_t* sprite_buffer = nullptr; // Pointer to PSRAM

// Partition reference
const esp_partition_t* sprite_part = nullptr;

// ========================================
// 1. PATCHABLE SPRITE STORAGE
// ========================================
// 8 frames * 32x32 pixels * 2 bytes = 16384 bytes
// The "__attribute__((aligned(4)))" keeps it safe in memory.
const uint8_t SPRITE_DATA[16384 + 16] __attribute__((aligned(4))) = { 
  'M','A','R','K','E','R','1','2','3', // Magic String for Website to find
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,0x00 
};

// ========================================
// PET STATS
// ========================================
struct Pet {
  int hunger;      // 0-100
  int happiness;   // 0-100
  int health;      // 0-100
  int age;         // Seconds
  bool alive;
  bool sick;
  int stage;       // 0=egg, 1=baby, 2=child, 3=adult
  int animFrame;   // Animation frame (0 or 1 for toggling)
  int state;       // 0=idle, 1=eating, 5=happy/playing, 6=dead
  int action;      // Action counter for temporary states
  
  // Movement
  float x;         // X position
  float y;         // Y position
  float vx;        // X velocity
  float vy;        // Y velocity
  
  // Menu selection
  int menuSelection; // 0=Feed, 1=Play, 2=Clean
};

Pet pet;

// ========================================
// ENCODER STATE
// ========================================
int lastEncoderCLK = HIGH;
int currentEncoderCLK;
unsigned long lastEncoderTime = 0;
const int ENCODER_DEBOUNCE = 5;

// ========================================
// TIMING
// ========================================
unsigned long lastUpdate = 0;
unsigned long lastAnim = 0;
unsigned long lastAge = 0;

const int UPDATE_INTERVAL = 5000;
const int ANIM_INTERVAL = 400; // Speed of animation toggle
const int AGE_INTERVAL = 1000;

// ========================================
// COLORS - Minimal palette (UI only)
// ========================================
#define BG_COLOR     0x0000   // Black
#define TEXT_COLOR   0xFFFF   // White

// ========================================
// HARDWARE PINS
// ========================================
#define ENCODER_CLK 38
#define ENCODER_DT 39
#define ENCODER_SW 41
#define TAC_SW 40         

// ========================================
// ICONS (8x8 for minimal stats)
// ========================================
const uint8_t iconHeart[] = { 0b01100110, 0b11111111, 0b11111111, 0b11111111, 0b01111110, 0b00111100, 0b00011000, 0b00000000 };
const uint8_t iconFood[]  = { 0b00011000, 0b00111100, 0b01111110, 0b11111111, 0b11111111, 0b11111111, 0b01111110, 0b00000000 };
const uint8_t iconStar[]  = { 0b00011000, 0b00011000, 0b11111111, 0b01111110, 0b00111100, 0b01011010, 0b10000001, 0b00000000 };

// ========================================
// FUNCTION PROTOTYPES
// ========================================
void initPet();
void updateStats();
void updateAnimation();
void drawPet();
void drawPatchableSprite(int x, int y, int frameIndex, int scale);
void drawMinimalUI();
void drawIcon(int x, int y, const uint8_t* icon, uint16_t color);
void feedPet();
void playWithPet();
void cleanPet();
void checkHealth();
void processEncoder();
void processButtons();
void showStats();

// ========================================
// SERIAL UPDATE PROTOCOL
// ========================================
#define CMD_UPDATE_SPRITES 0x42 

void setupSprites() {
  // 1. Find Partition
  sprite_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, (esp_partition_subtype_t)0x40, "sprites");
  if (!sprite_part) {
    Serial.println("❌ Error: 'sprites' partition not found. Check partitions.csv!");
    return;
  }

  // 2. Allocate PSRAM
  if (psramInit()) {
    Serial.println("✅ PSRAM Initialized");
    sprite_buffer = (uint8_t*) heap_caps_malloc(SPRITE_SHEET_SIZE, MALLOC_CAP_SPIRAM);
  } else {
    Serial.println("⚠️ PSRAM not found! Fallback to internal RAM.");
    sprite_buffer = (uint8_t*) malloc(SPRITE_SHEET_SIZE);
  }

  // 3. Load from Flash to RAM
  if (sprite_buffer) {
    esp_partition_read(sprite_part, 0, sprite_buffer, SPRITE_SHEET_SIZE);
    Serial.println("✅ Sprites loaded from Flash to RAM");
  }
}

void checkForSpriteUpdates() {
  // Simple Protocol: Send byte 0x42, then send 4096 bytes of raw data
  if (Serial.available() > 0) {
    uint8_t cmd = Serial.peek();
    
    if (cmd == CMD_UPDATE_SPRITES) {
      Serial.read(); // Consume command byte
      Serial.println("⬇️ Receiving Sprites...");
      
      // Wait for all data (simple blocking for safety)
      // In production, use a timeout
      int idx = 0;
      while (idx < SPRITE_SHEET_SIZE) {
        if (Serial.available()) {
          sprite_buffer[idx++] = Serial.read();
        }
      }

      // Save to Flash for persistence
      esp_partition_erase_range(sprite_part, 0, sprite_part->size);
      esp_partition_write(sprite_part, 0, sprite_buffer, SPRITE_SHEET_SIZE);
      
      Serial.println("✅ Sprites Updated & Saved!");
      // Force redraw
      tft.fillScreen(TFT_BLACK); 
    }
  }
}

// ========================================
// UPDATED DRAW FUNCTION
// ========================================
void drawPatchableSprite(int x, int y, int frameIndex, int scale) {
  if (!sprite_buffer) return;

  // Calculate offset: frameIndex * 32*32 * 2 bytes
  int offset = frameIndex * 2048; 

  // Draw pixel by pixel (simplified for scale support)
  for (int dy = 0; dy < 32; dy++) {
    for (int dx = 0; dx < 32; dx++) {
      // RGB565 is 2 bytes: High byte, Low byte
      // ESP32 is Little Endian, but TFT usually expects Big Endian bytes if swapBytes is on.
      // We read them exactly as they are in the array.
      int pxIndex = offset + (dy * 32 + dx) * 2;
      uint8_t hibyte = sprite_buffer[pxIndex];
      uint8_t lobyte = sprite_buffer[pxIndex + 1];
      uint16_t color = (hibyte << 8) | lobyte;

      // Transparent color (Magenta 0xF81F or Black 0x0000) check if needed
      if (color != 0x0000) { 
        if (scale == 1) {
          tft.drawPixel(x + dx, y + dy, color);
        } else {
          tft.fillRect(x + (dx * scale), y + (dy * scale), scale, scale, color);
        }
      }
    }
  }
}

// ========================================
// SETUP
// ========================================
void setup() {
  Serial.begin(115200);
  tft.init();
  tft.setRotation(5);
  tft.fillScreen(TFT_BLACK);
  
  setupSprites();
  initPet();
  drawMinimalUI();
  drawPet();
  
  // Debug: Show marker location and first sprite pixel
  Serial.println("\n🔍 DEBUG:");
  Serial.print("  SPRITE_DATA addr: 0x");
  Serial.println((unsigned long)SPRITE_DATA, HEX);
  Serial.print("  Marker: ");
  for(int i=0; i<9; i++) {
    Serial.print((char)SPRITE_DATA[i]);
  }
  Serial.println();
  Serial.print("  First pixel (after marker+16): ");
  Serial.print(SPRITE_DATA[16], HEX);
  Serial.print(" ");
  Serial.println(SPRITE_DATA[17], HEX);
}

// ========================================
// MAIN LOOP
// ========================================
void loop() {
  unsigned long now = millis();
  
  // Check for sprite updates via Serial
  checkForSpriteUpdates();
  
  processEncoder();
  processButtons();

  // Age
  if (now - lastAge >= AGE_INTERVAL && pet.alive) {
    lastAge = now;
    pet.age++;
    // Evolution logic (cosmetic mostly since sprites are fixed in patcher)
    if (pet.age > 180 && pet.stage < 3) pet.stage = 3;
    else if (pet.age > 120 && pet.stage < 2) pet.stage = 2;
    else if (pet.age > 60 && pet.stage < 1) pet.stage = 1;
  }
  
  // Stats
  if (now - lastUpdate >= UPDATE_INTERVAL && pet.alive) {
    lastUpdate = now;
    updateStats();
    checkHealth();
    drawMinimalUI();
  }
  
  // Animation
  if (now - lastAnim >= ANIM_INTERVAL) {
    lastAnim = now;
    updateAnimation();
    drawPet();
  }
  
  delay(10);
}

// ========================================
// PET LOGIC
// ========================================
void initPet() {
  pet.hunger = 70;
  pet.happiness = 70;
  pet.health = 100;
  pet.age = 0;
  pet.alive = true;
  pet.sick = false;
  pet.stage = 0;
  pet.animFrame = 0;
  pet.state = 0;
  pet.action = 0;
  pet.menuSelection = 0;
  
  // Center (adjusted for 32x32 sprite)
  pet.x = 49; 
  pet.y = 49;
  pet.vx = 0.5;
  pet.vy = 0.3;
}

void updateStats() {
  if (!pet.alive) return;
  pet.hunger = max(0, pet.hunger - 3);
  pet.happiness = max(0, pet.happiness - 2);

  if (pet.hunger < 20 || pet.happiness < 20) {
    pet.health = max(0, pet.health - 5);
  } else if (pet.hunger > 70 && pet.happiness > 70) {
    pet.health = min(100, pet.health + 2);
  }
  
  if (pet.action > 0) {
    pet.action--;
    if (pet.action == 0) pet.state = 0; // Back to idle
  }
}

void updateAnimation() {
  if (!pet.alive) return;
  pet.animFrame = (pet.animFrame + 1) % 2;
  
  // Movement (Bouncing) - adjusted for 32x32 sprite
  pet.x += pet.vx;
  pet.y += pet.vy;
  
  if (pet.x <= 0 || pet.x >= 98) {
    pet.vx = -pet.vx;
    pet.x = constrain(pet.x, 0, 98);
  }
  if (pet.y <= 16 || pet.y >= 98) {
    pet.vy = -pet.vy;
    pet.y = constrain(pet.y, 16, 98);
  }
  
  // Random jitter
  if (random(100) < 5) {
    pet.vx += random(-10, 11) / 20.0;
    pet.vy += random(-10, 11) / 20.0;
    pet.vx = constrain(pet.vx, -1.5, 1.5);
    pet.vy = constrain(pet.vy, -1.5, 1.5);
  }
}

void checkHealth() {
  if (pet.health < 30 && !pet.sick && pet.alive) {
    pet.sick = true;
    pet.state = 6; // Sick Visuals
    Serial.println("⚠️ Sick!");
  }
  
  if (pet.health <= 0 && pet.alive) {
    pet.alive = false;
    pet.state = 7; // Dead Visuals
    Serial.println("\n💀 Pet died...");
    
    tft.fillScreen(BG_COLOR);
    tft.setTextColor(TFT_RED);
    tft.setTextSize(2);
    tft.setCursor(35, 55);
    tft.println("R.I.P.");
    tft.setTextSize(1);
    tft.setCursor(38, 75);
    tft.println("Press reset");
  }
}

void feedPet() {
  if (!pet.alive) return;
  pet.hunger = min(100, pet.hunger + 25);
  pet.state = 1; // Eating
  pet.action = 3;
  drawMinimalUI();
  drawPet();
}

void playWithPet() {
  if (!pet.alive) return;
  pet.happiness = min(100, pet.happiness + 20);
  pet.state = 5; // Happy/Playing
  pet.action = 3;
  drawMinimalUI();
  drawPet();
}

void cleanPet() {
  if (!pet.alive) return;
  if (pet.sick) {
    pet.sick = false;
    pet.health = min(100, pet.health + 30);
    pet.state = 0;
  } else {
    pet.health = min(100, pet.health + 10);
  }
  drawMinimalUI();
  drawPet();
}

// ========================================
// DRAWING SYSTEM
// ========================================

void drawPet() {
  if (!pet.alive && pet.state != 7) return; 

  // Clear Playground Area only (16-130 pixels)
  // This prevents flickering the top menu bar
  tft.fillRect(0, 16, 130, 114, BG_COLOR);

  int frameIndex = 0;

  // LOGIC: Map current game state to Sprite Sheet Index
  if (pet.health <= 0) {
     frameIndex = 7; // Dead frame
  }
  else if (pet.sick) {
    frameIndex = 6; // Sick frame
  } 
  else if (pet.state == 1) { // EATING
    // Toggle frames 2 and 3
    frameIndex = (pet.animFrame == 0) ? 2 : 3;
  } 
  else if (pet.state == 5) { // HAPPY/PLAYING
    // Toggle frames 4 and 5
    frameIndex = (pet.animFrame == 0) ? 4 : 5;
  } 
  else { // IDLE
    // Toggle frames 0 and 1
    frameIndex = (pet.animFrame == 0) ? 0 : 1;
  }
  
  // Draw using the patched data
  // Scale = 1 for native 16x16, Scale = 2 for 32x32, etc.
  // Micromon usually looks best at 1x if pixel perfect, or 2x for retro chunkiness.
  drawPatchableSprite((int)pet.x, (int)pet.y, frameIndex, 1); 
}



void drawMinimalUI() {
  // Clear Top Bar
  tft.fillRect(0, 0, 130, 16, BG_COLOR);
  int y = 4;
  
  // FOOD
  uint16_t foodColor = (pet.menuSelection == 0) ? 0xFFFF : 0xFFE0; 
  drawIcon(4, y, iconFood, foodColor);
  tft.setTextColor(TEXT_COLOR, BG_COLOR);
  tft.setCursor(16, y); tft.print(pet.hunger);
  
  // PLAY
  uint16_t playColor = (pet.menuSelection == 1) ? 0xFFFF : 0x07FF; 
  drawIcon(50, y, iconStar, playColor);
  tft.setCursor(62, y); tft.print(pet.happiness);
  
  // HEALTH
  uint16_t healthColor = (pet.menuSelection == 2) ? 0xFFFF : 0xF800; 
  drawIcon(96, y, iconHeart, healthColor);
  tft.setCursor(108, y); tft.print(pet.health);
}

void drawIcon(int x, int y, const uint8_t* icon, uint16_t color) {
  for (int row = 0; row < 8; row++) {
    for (int col = 0; col < 8; col++) {
      if (icon[row] & (0x80 >> col)) {
        tft.drawPixel(x + col, y + row, color);
      }
    }
  }
}

// ========================================
// INPUTS
// ========================================
void processEncoder() {
  unsigned long now = millis();
  if (now - lastEncoderTime < ENCODER_DEBOUNCE) return;
  
  currentEncoderCLK = digitalRead(ENCODER_CLK);
  if (currentEncoderCLK != lastEncoderCLK && currentEncoderCLK == LOW) {
    lastEncoderTime = now;
    int dtValue = digitalRead(ENCODER_DT);
    
    if (dtValue != currentEncoderCLK) {
      pet.menuSelection++;
      if (pet.menuSelection > 2) pet.menuSelection = 0;
    } else {
      pet.menuSelection--;
      if (pet.menuSelection < 0) pet.menuSelection = 2;
    }
    drawMinimalUI();
  }
  lastEncoderCLK = currentEncoderCLK;
}

void processButtons() {
  static bool lastEncoderSW = HIGH;
  static bool lastTacSW = HIGH;
  static unsigned long lastButtonTime = 0;
  
  unsigned long now = millis();
  if (now - lastButtonTime < 200) return; // Debounce

  bool encoderSW = digitalRead(ENCODER_SW);
  if (encoderSW == LOW && lastEncoderSW == HIGH) {
    lastButtonTime = now;
    if (pet.menuSelection == 0) feedPet();
    else if (pet.menuSelection == 1) playWithPet();
    else cleanPet();
  }
  lastEncoderSW = encoderSW;

  bool tacSW = digitalRead(TAC_SW);
  if (tacSW == LOW && lastTacSW == HIGH) {
    lastButtonTime = now;
    showStats();
  }
  lastTacSW = tacSW;
}

void showStats() {
  Serial.println("\n📊 STATS:");
  Serial.println("  Food: " + String(pet.hunger));
  Serial.println("  Happy: " + String(pet.happiness));
  Serial.println("  Health: " + String(pet.health));
  Serial.println("  Age: " + String(pet.age) + "s");
}