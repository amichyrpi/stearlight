#pragma once

#define QUEST_POWER_FIFO "headset-power.fifo"

enum QuestPowerAction {
    QUEST_POWER_SLEEP = 's',
    QUEST_POWER_OFF = 'p',
    QUEST_POWER_REBOOT = 'r',
};
