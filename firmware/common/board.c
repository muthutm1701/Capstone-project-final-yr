/*
 * board.c - clocks, GPIO and USART2 for the NUCLEO-F446RE.
 * Register and HAL names checked against CMSIS stm32f446xx.h and HAL v1.8.6;
 * clock limits from RM0390 (Reset and clock control) - verify there.
 */
#include "board.h"
#include "stm32f4xx_hal.h"

static UART_HandleTypeDef s_huart2;
static volatile uint8_t   s_rx[BOARD_RX_SIZE];
static volatile uint32_t  s_rx_head, s_rx_tail, s_rx_dropped;

void board_fatal(void)
{
    __disable_irq();
    for (;;) {
        /* fast blink; if the IWDG is running it will reset us */
        GPIOA->ODR ^= GPIO_PIN_5;
        for (volatile uint32_t i = 0; i < 400000u; i++) { }
    }
}

void board_clock_init(void)
{
#if BOARD_SYSCLK_MHZ == 180
    RCC_OscInitTypeDef osc = { 0 };
    RCC_ClkInitTypeDef clk = { 0 };

    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

    /* HSI 16 MHz internal oscillator -> PLL (always present, no board jumpers) */
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSI;
    osc.HSIState = RCC_HSI_ON;
    osc.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSI;
    osc.PLL.PLLM = 8;                 /* 16 MHz / 8   = 2 MHz VCO input  */
    osc.PLL.PLLN = 180;               /* 2 MHz * 180  = 360 MHz VCO      */
    osc.PLL.PLLP = RCC_PLLP_DIV2;     /* 360 MHz / 2  = 180 MHz SYSCLK   */
    osc.PLL.PLLQ = 2;
    osc.PLL.PLLR = 2;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK)
        board_fatal();
    if (HAL_PWREx_EnableOverDrive() != HAL_OK)   /* needed above 168 MHz */
        board_fatal();

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;      /* HCLK 180 MHz              */
    clk.APB1CLKDivider = RCC_HCLK_DIV4;       /* PCLK1 45 MHz (max 45)     */
    clk.APB2CLKDivider = RCC_HCLK_DIV2;       /* PCLK2 90 MHz (max 90)     */
    /* 5 wait states for 150 < HCLK <= 180 MHz at 2.7-3.6 V (RM0390 flash section) */
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_5) != HAL_OK)
        board_fatal();
#elif BOARD_SYSCLK_MHZ == 16
    SystemCoreClockUpdate();                  /* stay on HSI, the reset default */
#else
#error "BOARD_SYSCLK_MHZ must be 180 or 16"
#endif
}

void board_gpio_init(void)
{
    GPIO_InitTypeDef g = { 0 };

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();

    g.Pin = GPIO_PIN_5 | GPIO_PIN_8;          /* LD2 + trace pin */
    g.Mode = GPIO_MODE_OUTPUT_PP;
    g.Pull = GPIO_NOPULL;
    g.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5 | GPIO_PIN_8, GPIO_PIN_RESET);
    HAL_GPIO_Init(GPIOA, &g);

    g.Pin = GPIO_PIN_13;                      /* B1 (external pull-up on the board) */
    g.Mode = GPIO_MODE_INPUT;
    g.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOC, &g);
}

void board_led_set(int on) { HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, on ? GPIO_PIN_SET : GPIO_PIN_RESET); }
void board_led_toggle(void) { HAL_GPIO_TogglePin(GPIOA, GPIO_PIN_5); }
int  board_button_pressed(void) { return HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_13) == GPIO_PIN_RESET; }
void board_trace(int on) { GPIOA->BSRR = on ? GPIO_PIN_8 : ((uint32_t)GPIO_PIN_8 << 16); }

void board_uart_init(uint32_t baud)
{
    GPIO_InitTypeDef g = { 0 };

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_USART2_CLK_ENABLE();
    g.Pin = GPIO_PIN_2 | GPIO_PIN_3;
    g.Mode = GPIO_MODE_AF_PP;
    g.Pull = GPIO_PULLUP;
    g.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    g.Alternate = GPIO_AF7_USART2;
    HAL_GPIO_Init(GPIOA, &g);

    s_huart2.Instance = USART2;
    s_huart2.Init.BaudRate = baud;
    s_huart2.Init.WordLength = UART_WORDLENGTH_8B;
    s_huart2.Init.StopBits = UART_STOPBITS_1;
    s_huart2.Init.Parity = UART_PARITY_NONE;
    s_huart2.Init.Mode = UART_MODE_TX_RX;
    s_huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    s_huart2.Init.OverSampling = UART_OVERSAMPLING_16;
    if (HAL_UART_Init(&s_huart2) != HAL_OK)
        board_fatal();

    s_rx_head = s_rx_tail = 0;
    USART2->CR1 |= USART_CR1_RXNEIE;          /* interrupt on every received byte */
    HAL_NVIC_SetPriority(USART2_IRQn, 6, 0);  /* below FreeRTOS syscall priority 5 */
    HAL_NVIC_EnableIRQ(USART2_IRQn);
}

/* Reading SR then DR clears RXNE and the error flags (ORE/FE/NE). */
void USART2_IRQHandler(void)
{
    uint32_t sr = USART2->SR;

    if (sr & (USART_SR_RXNE | USART_SR_ORE | USART_SR_FE | USART_SR_NE)) {
        uint8_t b = (uint8_t)USART2->DR;
        uint32_t next = (s_rx_head + 1u) & (BOARD_RX_SIZE - 1u);
        if (sr & USART_SR_ORE)
            s_rx_dropped++;
        if (next != s_rx_tail) {
            s_rx[s_rx_head] = b;
            s_rx_head = next;
        } else {
            s_rx_dropped++;
        }
    }
}

void board_uart_write(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len--) {
        while (!(USART2->SR & USART_SR_TXE)) { }
        USART2->DR = *p++;
    }
}

void board_uart_flush(void)
{
    while (!(USART2->SR & USART_SR_TC)) { }
}

int board_uart_getc(uint8_t *c)
{
    if (s_rx_tail == s_rx_head)
        return 0;
    *c = s_rx[s_rx_tail];
    s_rx_tail = (s_rx_tail + 1u) & (BOARD_RX_SIZE - 1u);
    return 1;
}

uint32_t board_uart_rx_dropped(void) { return s_rx_dropped; }

__attribute__((weak)) void board_uart_lock(void) { }
__attribute__((weak)) void board_uart_unlock(void) { }
