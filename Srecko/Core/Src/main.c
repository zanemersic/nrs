/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
/* =====================================================================
   NASTAVITVE – vse spremembe na zagovoru so najprej TUKAJ (samo stevilke).
   Vsi casi so v milisekundah; program jih sam preracuna glede na takt.
   ===================================================================== */
#define TICK_US          1000U  /* perioda prekinitve TIM2 v us (1000 = 1 ms, 10000 = 10 ms) */
#define TIM_PSC          0U     /* predelitelj TIM2: 0 = izracuna se sam iz takta (1 korak = 1 us);
                                   ce vpises stevilo (npr. 7199), velja to; ARR se vedno izracuna iz TICK_US */

#define REF_ON_MS        100U   /* PE08: koliko ms je v stanju 1 */
#define REF_OFF_MS       100U   /* PE08: koliko ms je v stanju 0 */

#define DEBOUNCE_MS      30U    /* pritisk velja po 30 ms stabilne 1 */
#define RELEASE_MS       33U    /* spust velja po 33 ms stabilne 0 (RC filter tipke) vedno debounce+3*/
#define LONG_PRESS_MS    500U   /* od tu naprej je pritisk dolg */
#define VERY_LONG_MS     0U     /* zelo dolg pritisk (0 = izklopljeno) */

#define NUM_POS          6U     /* stevilo polozajnih LED (PE09 ...) */
#define NUM_DIRS         2U     /* 2 = naprej/nazaj, 3 = naprej/nazaj/stoj */
#define START_POS        0U     /* zacetni polozaj (0 = PE09) */
#define START_DIR        0U     /* zacetna smer (0 = naprej) */

#define USER_PERIOD_MS   0U     /* lastno periodicno opravilo (0 = izklopljeno) */

#define REF_PIN          GPIO_PIN_8   /* PE08 */
#define POS_FIRST_BIT    9U           /* PE09 */
#define DIR_PIN          GPIO_PIN_15  /* PE15 */

/* izpeljano – ne spreminjaj */
#define POS_MASK   (((1UL << NUM_POS) - 1UL) << POS_FIRST_BIT)
#define MS(x)      ((uint32_t)(x) * 1000UL)   /* ms -> us */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
I2C_HandleTypeDef hi2c1;

SPI_HandleTypeDef hspi1;

TIM_HandleTypeDef htim2;

/* USER CODE BEGIN PV */
static volatile uint32_t ref_on_ms  = REF_ON_MS;   /* casa PE08 sta spremenljivki, */
static volatile uint32_t ref_off_ms = REF_OFF_MS;  /* da ju lahko spremeni tudi tipka */
static volatile uint32_t ref_us = 0;               /* koliko us traja trenutna faza PE08 */
static volatile uint8_t  ref_level = 0;            /* stanje PE08 */

static volatile uint8_t  pos = START_POS;          /* 0 -> PE09, 1 -> PE10 ... */
static volatile uint8_t  dir = START_DIR;          /* 0 naprej, 1 nazaj, 2 stoj */

static volatile uint8_t  pressed = 0;              /* 0 = tipka spuscena, 1 = pritisnjena */
static volatile uint8_t  btn_last = 0;             /* zadnji vzorec PA0 */
static volatile uint32_t stable_us = 0;            /* koliko us je PA0 nespremenjen */
static volatile uint32_t press_us = 0;             /* trajanje pritiska v us */
static volatile uint8_t  long_hold_done = 0;       /* on_long_hold() ze klican */
static volatile uint32_t user_period_ms = USER_PERIOD_MS; /* perioda lastnega opravila (0 = izklop) */
static volatile uint32_t user_us = 0;              /* stevec za lastno opravilo */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_I2C1_Init(void);
static void MX_SPI1_Init(void);
static void MX_TIM2_Init(void);
/* USER CODE BEGIN PFP */
/* (brez "static": ce orodja ne uporabis, prevajalnik ne opozarja) */
void led(uint32_t pin, uint32_t on);
void show_pos(void);
void show_dir(void);
void move(int32_t steps);
void step(void);
void set_pos(uint8_t p);
void next_dir(void);
/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* ===================== POMOZNE FUNKCIJE (orodja) ===================== */
void led(uint32_t pin, uint32_t on)          /* prizgi/ugasni katerikoli PE pin */
{
  GPIOE->BSRR = on ? pin : (pin << 16);
}

void show_pos(void)                          /* sveti natanko ena polozajna LED */
{
  uint32_t on = 1UL << (POS_FIRST_BIT + pos);
  GPIOE->BSRR = ((POS_MASK & ~on) << 16) | on;      /* en atomaren zapis */
}

void show_dir(void)                          /* PE15: 0 ugasnjen, 1 prizgan, 2 utripa s PE08 */
{
  led(DIR_PIN, (dir == 1U) || (dir == 2U && ref_level));
}

void move(int32_t steps)                     /* premik za steps mest (+ naprej, - nazaj), krozno */
{
  int32_t n = (int32_t)NUM_POS;
  pos = (uint8_t)(((int32_t)pos + steps % n + n) % n);
  show_pos();
}

void step(void)                              /* en korak v trenutni smeri */
{
  if (dir == 0U)      move(+1);
  else if (dir == 1U) move(-1);                     /* dir 2 = stoj: ni premika */
}

void set_pos(uint8_t p)                      /* skok na polozaj p (0 = PE09) */
{
  pos = (uint8_t)(p % NUM_POS);
  show_pos();
}

void next_dir(void)                          /* naslednja smer: 0 -> 1 (-> 2) -> 0 */
{
  dir = (uint8_t)((dir + 1U) % NUM_DIRS);
  show_dir();
}

/* ===================== DOGODKI – TU NAPISES, KAJ SE ZGODI ===================== */
void on_short_press(void)      { step(); }      /* spust, 30 .. LONG_PRESS_MS */
void on_long_press(void)       { next_dir(); }  /* spust, >= LONG_PRESS_MS */
void on_very_long_press(void)  { }              /* spust, >= VERY_LONG_MS (ce > 0) */
void on_press(void)            { }              /* takoj ob potrjenem pritisku */
void on_long_hold(void)        { }              /* takoj, ko drzis LONG_PRESS_MS (pred spustom) */
void on_user_period(void)      { }              /* vsakih user_period_ms (ce > 0) */

/* Razvrstitev ob potrjenem spustu (ms = trajanje pritiska). */
void on_release(uint32_t ms)
{
  if (ms < DEBOUNCE_MS) return;                                  /* neveljaven */
  if (VERY_LONG_MS > 0U && ms >= VERY_LONG_MS) on_very_long_press();
  else if (ms >= LONG_PRESS_MS)                  on_long_press();
  else                                           on_short_press();
}

/* ===================== PREKINITEV TIM2 – vsakih TICK_US ===================== */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance != TIM2) return;

  /* 1) PE08 */
  ref_us += TICK_US;
  if (ref_us >= MS(ref_level ? ref_on_ms : ref_off_ms))
  {
    ref_us = 0;
    ref_level ^= 1U;
    led(REF_PIN, ref_level);
    if (dir == 2U) show_dir();                    /* nacin "stoj": PE15 utripa s PE08 */
  }

  /* 2) lastno periodicno opravilo */
  if (user_period_ms > 0U)
  {
    user_us += TICK_US;
    if (user_us >= MS(user_period_ms)) { user_us = 0; on_user_period(); }
  }

  /* 3) tipka PA0: vzorec + koliko casa je stabilen */
  uint8_t s = (GPIOA->IDR & GPIO_PIN_0) ? 1U : 0U;
  if (s != btn_last) { btn_last = s; stable_us = 0; }
  else if (stable_us < 0xF0000000UL) stable_us += TICK_US;

  if (!pressed)
  {
    if (s == 1U && stable_us >= MS(DEBOUNCE_MS))  /* pritisk potrjen */
    {
      pressed = 1U; press_us = 0; long_hold_done = 0;
      on_press();
    }
  }
  else
  {
    if (press_us < 0xF0000000UL) press_us += TICK_US;
    if (!long_hold_done && press_us >= MS(LONG_PRESS_MS))
    {
      long_hold_done = 1U;
      on_long_hold();
    }
    if (s == 0U && stable_us >= MS(RELEASE_MS))   /* spust potrjen */
    {
      pressed = 0U;
      on_release(press_us / 1000UL);
    }
  }
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_I2C1_Init();
  MX_SPI1_Init();
  MX_TIM2_Init();
  /* USER CODE BEGIN 2 */
  /* zacetno stanje izhodov */
  led(REF_PIN, 0);
  show_pos();
  show_dir();

  /* TIM2: f_TIM = PCLK1, ce je APB1 delilnik 1, sicer 2 x PCLK1 (pri 72 MHz: 72 MHz).
     PSC: TIM_PSC ali (TIM_PSC = 0) f_TIM / 1 MHz - 1  -> 72 MHz: 71, 48 MHz: 47.
     ARR: (PSC+1)(ARR+1) = f_TIM * TICK_US / 1 000 000  -> PSC 71, 1 ms: 999. */
  uint32_t f_tim = HAL_RCC_GetPCLK1Freq();
  if ((RCC->CFGR & RCC_CFGR_PPRE1) != RCC_CFGR_PPRE1_DIV1) f_tim *= 2U;
  uint32_t psc = (TIM_PSC > 0U) ? TIM_PSC : (f_tim / 1000000UL - 1UL);
  uint32_t arr = (uint32_t)(((uint64_t)f_tim * TICK_US) / ((uint64_t)(psc + 1UL) * 1000000ULL)) - 1UL;
  htim2.Instance->PSC = psc;
  htim2.Instance->ARR = arr;
  htim2.Instance->EGR = TIM_EGR_UG;                 /* PSC/ARR naj takoj veljata */
  __HAL_TIM_SET_COUNTER(&htim2, 0);
  __HAL_TIM_CLEAR_FLAG(&htim2, TIM_FLAG_UPDATE);    /* brez lazne prve prekinitve */
  HAL_TIM_Base_Start_IT(&htim2);                    /* start s prekinitvijo */
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};
  RCC_PeriphCLKInitTypeDef PeriphClkInit = {0};

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI|RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_BYPASS;
  RCC_OscInitStruct.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL9;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
  PeriphClkInit.PeriphClockSelection = RCC_PERIPHCLK_I2C1;
  PeriphClkInit.I2c1ClockSelection = RCC_I2C1CLKSOURCE_HSI;
  if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInit) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief I2C1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C1_Init(void)
{

  /* USER CODE BEGIN I2C1_Init 0 */

  /* USER CODE END I2C1_Init 0 */

  /* USER CODE BEGIN I2C1_Init 1 */

  /* USER CODE END I2C1_Init 1 */
  hi2c1.Instance = I2C1;
  hi2c1.Init.Timing = 0x00201D2B;
  hi2c1.Init.OwnAddress1 = 0;
  hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c1.Init.OwnAddress2 = 0;
  hi2c1.Init.OwnAddress2Masks = I2C_OA2_NOMASK;
  hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Analogue filter
  */
  if (HAL_I2CEx_ConfigAnalogFilter(&hi2c1, I2C_ANALOGFILTER_ENABLE) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Digital filter
  */
  if (HAL_I2CEx_ConfigDigitalFilter(&hi2c1, 0) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C1_Init 2 */

  /* USER CODE END I2C1_Init 2 */

}

/**
  * @brief SPI1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_SPI1_Init(void)
{

  /* USER CODE BEGIN SPI1_Init 0 */

  /* USER CODE END SPI1_Init 0 */

  /* USER CODE BEGIN SPI1_Init 1 */

  /* USER CODE END SPI1_Init 1 */
  /* SPI1 parameter configuration*/
  hspi1.Instance = SPI1;
  hspi1.Init.Mode = SPI_MODE_MASTER;
  hspi1.Init.Direction = SPI_DIRECTION_2LINES;
  hspi1.Init.DataSize = SPI_DATASIZE_4BIT;
  hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi1.Init.NSS = SPI_NSS_SOFT;
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_4;
  hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1.Init.CRCPolynomial = 7;
  hspi1.Init.CRCLength = SPI_CRC_LENGTH_DATASIZE;
  hspi1.Init.NSSPMode = SPI_NSS_PULSE_ENABLE;
  if (HAL_SPI_Init(&hspi1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN SPI1_Init 2 */

  /* USER CODE END SPI1_Init 2 */

}

/**
  * @brief TIM2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM2_Init(void)
{

  /* USER CODE BEGIN TIM2_Init 0 */

  /* USER CODE END TIM2_Init 0 */

  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};

  /* USER CODE BEGIN TIM2_Init 1 */

  /* USER CODE END TIM2_Init 1 */
  htim2.Instance = TIM2;
  htim2.Init.Prescaler = 71;
  htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim2.Init.Period = 999;
  htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;
  if (HAL_TIM_Base_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim2, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM2_Init 2 */

  /* USER CODE END TIM2_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOE_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOF_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOE, CS_I2C_SPI_Pin|LD4_Pin|LD3_Pin|LD5_Pin
                          |LD7_Pin|LD9_Pin|LD10_Pin|LD8_Pin
                          |LD6_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pins : DRDY_Pin MEMS_INT3_Pin MEMS_INT4_Pin MEMS_INT1_Pin
                           MEMS_INT2_Pin */
  GPIO_InitStruct.Pin = DRDY_Pin|MEMS_INT3_Pin|MEMS_INT4_Pin|MEMS_INT1_Pin
                          |MEMS_INT2_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_EVT_RISING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOE, &GPIO_InitStruct);

  /*Configure GPIO pins : CS_I2C_SPI_Pin LD4_Pin LD3_Pin LD5_Pin
                           LD7_Pin LD9_Pin LD10_Pin LD8_Pin
                           LD6_Pin */
  GPIO_InitStruct.Pin = CS_I2C_SPI_Pin|LD4_Pin|LD3_Pin|LD5_Pin
                          |LD7_Pin|LD9_Pin|LD10_Pin|LD8_Pin
                          |LD6_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOE, &GPIO_InitStruct);

  /*Configure GPIO pin : B1_Pin */
  GPIO_InitStruct.Pin = B1_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(B1_GPIO_Port, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
