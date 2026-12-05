/* Shared virtual M space between PLCs over ESP-NOW. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fxlinks.h"

/* Starts ESP-NOW after esp_wifi_start(). `pub65` = release public key (table signature). */
bool links_start(const char *station, const uint8_t link_key[FL_KEY_LEN], const uint8_t pub65[65]);
/* Prototype only: a click on the model PLC (MQTT emu/click). */
bool links_click(uint8_t input, uint8_t click);
/* Zone command (Home Assistant): request ON/OFF on the next PLC step. */
bool links_zone(uint8_t zone, bool on);
/* One step on the PLC (plc task, every 100 ms, session open). Returns fl_plc_state_t, -1 = off. */
int links_plc_step(const fl_plc_t *port);
/* Y image D32..D33 from the last step; false = PLC not OK. */
bool links_y(uint32_t *y);
/* Neighbour map JSON {"me","nb":[{st,mac,rssi,min,max,age_s,n}]} for links/neighbors. */
int links_neighbors(char *b, size_t n);
/* HA: toggle own virtual lamp (type 1..4, input 0..23) through the D88..D95 mailbox. */
bool links_vbit(uint8_t type, uint8_t input);
/* Own virtual lamps (D24..D31) as 24-bit masks per click type; false = no fresh base. */
bool links_own(uint32_t mask[FL_TYPES]);
/* The running program has the clock mailbox D80..D87 (D41 bit 0, signature valid). */
bool links_clock_ok(void);
/* The v3 program (signature D35) was seen in the last status read. */
bool links_program_ok(void);
/* D621 of a PLC with the table interpreter: 3 = table in use, 1 = header only (1:1), 0 = none; -1 unknown */
int links_tbl_pstat(void);
/* true while a table transaction runs: the plc task takes the next step without the 100 ms pause */
bool links_tbl_busy(void);
/* true once after a table commit or a change of D621: text for links/result (HA panel, timing) */
bool links_tbl_event(char *b, size_t n);
/* plc task: the session was reopened (outcome of a request in flight unknown). */
void links_session_lost(void);
/* Signed table message ("FXL1"...). Returns "ok" or the reason. */
const char *links_table_message(const uint8_t *b, size_t n);
/* JSON fragment "links":{...} for the diag topic. */
int links_status(char *b, size_t n);
