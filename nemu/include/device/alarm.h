/***************************************************************************************
 * Copyright (c) 2014-2024 Zihao Yu, Nanjing University
 *
 * NEMU is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 *
 * See the Mulan PSL v2 for more details.
 ***************************************************************************************/

#ifndef __DEVICE_ALARM_H__
#define __DEVICE_ALARM_H__

/* Host presentation and input polling stay independent of guest IRQ rate. */
#define DEVICE_HZ 60
#define TIMER_HZ 60

/* SIGVTALRM may interrupt any host thread. The signal handler only sets a
 * lock-free flag. The CPU thread consumes it at an instruction boundary. */
extern unsigned char alarm_pending;
void alarm_dispatch(void);

typedef void (*alarm_handler_t)();
void add_alarm_handle(alarm_handler_t h);

#endif
