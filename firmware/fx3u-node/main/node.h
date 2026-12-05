#pragma once

#include <stdbool.h>

/* Starts configuration, Wi-Fi/MQTT (if configured), PLC task and button task. */
void node_start(bool pins_ok);
