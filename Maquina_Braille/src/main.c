#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_rom_sys.h"

// --- Pin Definitions ---
#define DIR_PIN_X    GPIO_NUM_5
#define STEP_PIN_X   GPIO_NUM_4
#define EN_PIN_X     GPIO_NUM_8   // DRV8825 ENABLE - active LOW

#define DIR_PIN_Y    GPIO_NUM_7
#define STEP_PIN_Y   GPIO_NUM_6
#define EN_PIN_Y     GPIO_NUM_9   // DRV8825 ENABLE - active LOW

#define SOLENOID_PIN GPIO_NUM_15

#define MODE0_PIN GPIO_NUM_14
#define MODE1_PIN GPIO_NUM_13
#define MODE2_PIN GPIO_NUM_12

// --- Limit Switches (Fin de carrera) ---
#define LIMIT_PIN_X  GPIO_NUM_16
#define LIMIT_PIN_Y  GPIO_NUM_17

// --- Machine Properties ---
// Polea 12mm (37.7mm/rev) a 1/32 microstepping
#define STEPS_PER_MM_X 169.765f
#define STEPS_PER_MM_Y 169.765f
#define STEP_DELAY_US  100
#define HOMING_DELAY_US 100 // Más lento para buscar el origen con seguridad

// Cambia a 1 si tus motores van al revés hacia el interruptor
#define HOMING_DIR_X 0 
#define HOMING_DIR_Y 0 

// --- State ---
float current_x = 0.0f;
float current_y = 0.0f;
float current_z = 0.0f;
static int incremental_mode = 0;  // 0 = G90 absolute, 1 = G91 incremental

#define BUF_SIZE 256

// --------------------------------------------------------------------------
// USB Serial JTAG helper
// --------------------------------------------------------------------------
static void usb_send(const char *str) {
    usb_serial_jtag_write_bytes((const uint8_t *)str, strlen(str), 20 / portTICK_PERIOD_MS);
}

// --------------------------------------------------------------------------
// Hardware init
// --------------------------------------------------------------------------
void init_hardware(void) {
    gpio_set_direction(DIR_PIN_X,    GPIO_MODE_OUTPUT);
    gpio_set_direction(STEP_PIN_X,   GPIO_MODE_OUTPUT);
    gpio_set_direction(EN_PIN_X,     GPIO_MODE_OUTPUT);
    gpio_set_direction(DIR_PIN_Y,    GPIO_MODE_OUTPUT);
    gpio_set_direction(STEP_PIN_Y,   GPIO_MODE_OUTPUT);
    gpio_set_direction(EN_PIN_Y,     GPIO_MODE_OUTPUT);
    gpio_set_direction(SOLENOID_PIN, GPIO_MODE_OUTPUT);

    // Configurar pines de fin de carrera con Pull-Up interno
    gpio_set_direction(LIMIT_PIN_X, GPIO_MODE_INPUT);
    gpio_pullup_en(LIMIT_PIN_X);
    gpio_set_direction(LIMIT_PIN_Y, GPIO_MODE_INPUT);
    gpio_pullup_en(LIMIT_PIN_Y);

    gpio_set_level(EN_PIN_X, 1);     
    gpio_set_level(EN_PIN_Y, 1);
    gpio_set_level(SOLENOID_PIN, 0); 

    usb_serial_jtag_driver_config_t cfg = {
        .rx_buffer_size = 1024,
        .tx_buffer_size = 1024,
    };
    usb_serial_jtag_driver_install(&cfg);

    gpio_set_direction(MODE0_PIN, GPIO_MODE_OUTPUT);
    gpio_set_direction(MODE1_PIN, GPIO_MODE_OUTPUT);
    gpio_set_direction(MODE2_PIN, GPIO_MODE_OUTPUT);

    gpio_set_level(MODE0_PIN, 1);
    gpio_set_level(MODE1_PIN, 1);
    gpio_set_level(MODE2_PIN, 1);
}

// --------------------------------------------------------------------------
// Homing Routine (Busca el origen)
// --------------------------------------------------------------------------
void home_axis(gpio_num_t step_pin, gpio_num_t dir_pin, gpio_num_t limit_pin, int dir_towards_home) {
    gpio_set_level(dir_pin, dir_towards_home);
    
    // Avanzar hasta que el interruptor toque tierra (GND = nivel 0)
    while (gpio_get_level(limit_pin) == 1) {
        gpio_set_level(step_pin, 1);
        esp_rom_delay_us(HOMING_DELAY_US);
        gpio_set_level(step_pin, 0);
        esp_rom_delay_us(HOMING_DELAY_US);
    }
}

void execute_homing(void) {
    gpio_set_level(EN_PIN_X, 0);
    gpio_set_level(EN_PIN_Y, 0);
    vTaskDelay(pdMS_TO_TICKS(5));

    // Buscar cero en Y primero, luego en X (puedes invertir el orden si lo prefieres)
    home_axis(STEP_PIN_Y, DIR_PIN_Y, LIMIT_PIN_Y, HOMING_DIR_Y);
    home_axis(STEP_PIN_X, DIR_PIN_X, LIMIT_PIN_X, HOMING_DIR_X);

    // Apagar motores y resetear coordenadas a cero
    gpio_set_level(EN_PIN_X, 1);
    gpio_set_level(EN_PIN_Y, 1);
    current_x = 0.0f;
    current_y = 0.0f;
}

// --------------------------------------------------------------------------
// Move motors to absolute XY position using Bresenham stepping
// --------------------------------------------------------------------------
// Añadir estas dos variables globales para rastrear pasos exactos
long current_steps_x = 0;
long current_steps_y = 0;

// --------------------------------------------------------------------------
// Step a single axis by a signed number of steps
// --------------------------------------------------------------------------
static void step_axis(gpio_num_t step_pin, gpio_num_t dir_pin, gpio_num_t en_pin, long steps) {
    if (steps == 0) return;

    gpio_set_level(en_pin, 0);
    gpio_set_level(dir_pin, (steps >= 0) ? 1 : 0);
    vTaskDelay(pdMS_TO_TICKS(5));

    long abs_steps = labs(steps);
    for (long i = 0; i < abs_steps; i++) {
        gpio_set_level(step_pin, 1);
        esp_rom_delay_us(STEP_DELAY_US);
        gpio_set_level(step_pin, 0);
        esp_rom_delay_us(STEP_DELAY_US);
    }
}

// --------------------------------------------------------------------------
// Move motors to absolute XY position (Y first, 500ms wait, then X)
// --------------------------------------------------------------------------
void move_to(float tx, float ty) {
    // 1. Calcular el objetivo ABSOLUTO en pasos desde el origen (0,0)
    long target_steps_x = (long)round(tx * STEPS_PER_MM_X);
    long target_steps_y = (long)round(ty * STEPS_PER_MM_Y);

    // 2. Calcular cuántos pasos hay que dar desde nuestra posición actual en pasos
    long sx = target_steps_x - current_steps_x;
    long sy = target_steps_y - current_steps_y;

    if (sx == 0 && sy == 0) return;

    // Mover Y completamente primero; esperar 500ms antes de mover X
    if (sy != 0) {
        step_axis(STEP_PIN_Y, DIR_PIN_Y, EN_PIN_Y, sy);
        if (sx != 0) {
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }

    if (sx != 0) {
        step_axis(STEP_PIN_X, DIR_PIN_X, EN_PIN_X, sx);
    }

    // 3. Actualizar la posición real absoluta
    current_steps_x = target_steps_x;
    current_steps_y = target_steps_y;
    current_x = tx;
    current_y = ty;
}

// --------------------------------------------------------------------------
// Fire solenoid punch
// --------------------------------------------------------------------------
// --------------------------------------------------------------------------
// Fire solenoid punch (Golpes lentos y de alta precisión)
// --------------------------------------------------------------------------
void fire_solenoid(void) {
    // 1. ESTABILIZACIÓN LARGA: Espera casi medio segundo a que el motor rápido frene y deje de vibrar
    vTaskDelay(pdMS_TO_TICKS(400)); 

    // 2. BUCLE DE 3 GOLPES LENTOS
    for (int i = 0; i < 1; i++) {
        // Disparo
        gpio_set_level(SOLENOID_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(80)); // Tiempo de empuje (fuerza del golpe)

        // Retracción
        gpio_set_level(SOLENOID_PIN, 0);
        
        // Pausa larga entre golpes para que el punzón suba y el cabezal se estabilice
        vTaskDelay(pdMS_TO_TICKS(500)); 
    }
    
    // 3. ESTABILIZACIÓN FINAL: Asegura que el punzón esté totalmente retraído antes de que el motor arranque rápido
    vTaskDelay(pdMS_TO_TICKS(500)); 
}

// --------------------------------------------------------------------------
// G-Code parser
// --------------------------------------------------------------------------
void execute_gcode(char *raw) {
    char *c = strchr(raw, ';');
    if (c) *c = '\0';

    char line[BUF_SIZE];
    strncpy(line, raw, BUF_SIZE - 1);
    line[BUF_SIZE - 1] = '\0';
    for (int i = 0; line[i]; i++) {
        if (line[i] >= 'a' && line[i] <= 'z') line[i] -= 32;
    }

    char *p = line;
    while (*p == ' ') p++;
    if (*p == '\0') { usb_send("ok\n"); return; }

    float px = 0, py = 0, pz = 0;
    int hx = 0, hy = 0, hz = 0;
    char *q = p;
    while (*q) {
        if      (*q == 'X') { px = atof(q + 1); hx = 1; }
        else if (*q == 'Y') { py = atof(q + 1); hy = 1; }
        else if (*q == 'Z') { pz = atof(q + 1); hz = 1; }
        q++;
    }

    int has_motion = 0;
    q = p;
    while (*q) {
        if (*q == 'G') {
            int n = atoi(q + 1);
            if      (n == 90) incremental_mode = 0;
            else if (n == 91) incremental_mode = 1;
            else if (n == 92) { 
                // G92: Forzar la posición actual a un nuevo valor
                if (hx) {
                    current_x = px;
                    current_steps_x = (long)round(px * STEPS_PER_MM_X); // Sincroniza los pasos en X
                }
                if (hy) {
                    current_y = py;
                    current_steps_y = (long)round(py * STEPS_PER_MM_Y); // Sincroniza los pasos en Y
                }
            }
            else if (n == 28) {
                // G28: Ejecutar rutina de Homing
                execute_homing();
            }
            else if (n == 0 || n == 1) has_motion = 1;
        } else if (*q == 'M') {
            int n = atoi(q + 1);
            if (n == 30) move_to(0.0f, 0.0f);
        }
        q++;
    }

    if (has_motion) {
        float tx = current_x, ty = current_y, tz = current_z;

        if (hx) tx = incremental_mode ? current_x + px : px;
        if (hy) ty = incremental_mode ? current_y + py : py;
        if (hz) tz = incremental_mode ? current_z + pz : pz;

        if (hz && tz < 0.0f) fire_solenoid();
        current_z = 0.0f;

        if (tx != current_x || ty != current_y) move_to(tx, ty);
    }

    usb_send("ok\n");
}

// --------------------------------------------------------------------------
// Main task
// --------------------------------------------------------------------------
void gcode_task(void *pvParameters) {
    uint8_t buf[BUF_SIZE];
    char    line[BUF_SIZE];
    int     idx = 0;

    vTaskDelay(pdMS_TO_TICKS(500));
    usb_send("Grbl 1.1h ['$']\n");
    usb_send("ok\n");

    while (1) {
        int len = usb_serial_jtag_read_bytes(buf, sizeof(buf) - 1, 20 / portTICK_PERIOD_MS);

        for (int i = 0; i < len; i++) {
            char ch = (char)buf[i];
            if (ch == '\n' || ch == '\r') {
                if (idx > 0) {
                    line[idx] = '\0';
                    execute_gcode(line);
                    idx = 0;
                }
            } else {
                if (idx < BUF_SIZE - 1) line[idx++] = ch;
            }
        }

        if (len == 0) vTaskDelay(pdMS_TO_TICKS(5));
    }
}

// --------------------------------------------------------------------------
// Entry point
// --------------------------------------------------------------------------
void app_main(void) {
    init_hardware();
    xTaskCreate(gcode_task, "gcode_parser", 4096, NULL, 10, NULL);
}