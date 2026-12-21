static void flag(volatile int *ready) {
  while (*ready == 0) {
  }
}

static void leaves(void) {
  for (;;) {
    break;
  }
}

void delay_ms(int n);

static void pause(int n) {
  for (;;) {
    delay_ms(n);
    break;
  }
}
