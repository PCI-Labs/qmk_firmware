#pragma once

#include "quantum.h"

#define ADVANCED_REPORT 0x15
#define ADVANCED_LIMIT 32
#define ADVANCED_ENTRY_SIZE 20
#define ADVANCED_TABLE_SIZE (2 + ADVANCED_LIMIT * ADVANCED_ENTRY_SIZE)

typedef struct {
    uint8_t tick_rate;
    uint8_t count;
    uint8_t entries[ADVANCED_LIMIT][ADVANCED_ENTRY_SIZE];
} advanced_table_t;

void pcilabs_advanced_load(const advanced_table_t *table);
void pcilabs_advanced_clear(void);
void pcilabs_advanced_scan(matrix_row_t *keyboard, const matrix_row_t *physical, uint32_t now);
void pcilabs_advanced_receive(const uint8_t *data, uint8_t length, advanced_table_t *table, uint16_t epoch, bool armed);
bool pcilabs_advanced_physical_released(void);
bool pcilabs_advanced_input_down(uint8_t row, uint8_t col);
bool pcilabs_advanced_input_can_rearm(uint8_t row, uint8_t col, uint16_t depth);
bool pcilabs_advanced_code_edge(uint8_t code, bool pressed);
void pcilabs_advanced_layer_edge(uint8_t layer, bool pressed);
void pcilabs_advanced_reset_owners(void);
