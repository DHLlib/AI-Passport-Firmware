// main/agent_sfx.h —— Agent Link 的短提示音。
#pragma once

typedef enum {
    AGENT_SFX_READY = 0,
    AGENT_SFX_RUNNING,
    AGENT_SFX_DONE,
    AGENT_SFX_ERROR,
    AGENT_SFX_NOTIFY,
} agent_sfx_t;

void agent_sfx_start(void);
void agent_sfx_stop(void);
void agent_sfx_play(agent_sfx_t sound);
