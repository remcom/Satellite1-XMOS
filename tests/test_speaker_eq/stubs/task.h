#pragma once
#define xTaskCreate(f, name, stack, arg, prio, handle) (f)(arg)
