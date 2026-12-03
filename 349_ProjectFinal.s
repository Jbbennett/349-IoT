			area Project, code, readonly
			export __main
RCC_AHB1ENR	equ 0x40023830 ;GPIO Clocks
RCC_APB1ENR	equ 0x40023840 ;TIM Clock
RCC_APB2ENR	equ 0x40023844 ;ADC Clock

GPIOA 		equ 0x40020000 ;GPIOA Base address
GPIOB		equ 0x40020400 ;GPIOB Base address
TIM2		equ 0x40000000 ;TIM2 Base address
ADC1		equ 0x40012000 ;ADC1 Base address
USART1		equ 0x40011000 ;USART1 Base address

;                     --- GPIO Register Offsets ---
GPIO_MODER  equ 0x00 ;GPIO Port Mode Register
GPIO_PUPDR  equ 0x0C ;GPIO Pull-up/Pull-down Register
GPIO_IDR    equ 0x10 ;GPIO Input Data Register
GPIO_ODR    equ 0x14 ;GPIO Output Data Register
GPIO_AFRL   equ 0x20 ;GPIO Alternate Function Low Register (Pins 0-7)
GPIO_AFRH   equ 0x24 ;GPIO Alternate Function High Register (Pins 8-15)

;                     --- USART1 Register Offsets ---
USART_SR    equ 0x00 ;USART Status Register (TXE in Bit 7)
USART_DR    equ 0x04 ;USART Data Register
USART_BRR   equ 0x08 ;USART Baud Rate Register
USART_CR1   equ 0x0C ;USART Control Register 1

;                     --- TIM2 Register Offsets (General-Purpose Timer) ---
CR1    equ 0x00 ;TIM Control Register 1 (Counter enable, ARPE)
EGR    equ 0x14 ;TIM Event Generation Register (Force update event UG)
CCMR1  equ 0x18 ;TIM Capture/Compare Mode Register 1 (PWM Mode 1 + Preload)
CCER   equ 0x20 ;TIM Capture/Compare Enable Register (Channel output enable)
PSC    equ 0x28 ;TIM Prescaler Register
ARR    equ 0x2C ;TIM Auto-Reload Register
CCR1   equ 0x34 ;TIM Capture/Compare Register 1 (Channel 1 duty cycle)
CCR2   equ 0x38 ;TIM Capture/Compare Register 2 (Channel 2 duty cycle)

;                     --- ADC1 Register Offsets ---
SR      	equ 0x00 ;ADC Status Register (Bit 1 = EOC)
CR2     	equ 0x08 ;ADC Control Register 2 (Bit 0 = ADON, Bit 30 = SWSTART)
SQR3    	equ 0x34 ;ADC Regular Sequence Register 3 (1st conversion channel)
DR      	equ 0x4C ;ADC Regular Data Register (12-bit result: 0-4095)

__main		proc 
			
			
			
			mov r10, #1500			; servo 1 pwm counter
			mov r11, #1500			; servo 2 pwm counter
			ldr r9, =800
			bl initGPIO
			bl initUART
			
			
loop_read	bl readInputs		; Returns R4=PA4, R5=PA6, R6=PA7, R7=PB0

			bl delay
			
			bl updtServo1		;adjusts the elevation of the panel based on sensor values
			bl updtServo2		;adjusts the azimuth based on sensor values
			bl sendTelemetry
			b loop_read
			
			endp
			



updtServo1  function
			ldr r0, =TIM2
			sub r5, r5, #2000
			add r1, r4, r5	; total top 
			add r2, r6, r7	; total bottom
			subs r3, r1, r2	; top - bottom = (more up or down)
			
			mov r8, r3
			rsbmi r8, r8, #0	
			
			
			cmp r8, r9
			bge valid1
			bx lr
			
valid1		cmp r3, #0
			blt lower1
			
			add r10, r10, #10
			cmp r10, #2000
			movgt r10, #2000
			str r10, [r0, #CCR1]
			bx lr

lower1      sub r10, r10, #10
            cmp r10, #1000
            movlt r10, #1000
            str r10, [r0, #CCR1]
            bx lr
			
			endp
				
updtServo2  function
			ldr r0, =TIM2
			add r1, r4, r6		; total left 
			add r2, r5, r7		; total right
			subs r3, r1, r2		; left - right = (more left or right)
			
			mov r8, r3
			rsbmi r8, r8, #0	; absolute value

			cmp r8, r9 		; checks to see if total difference is within threshold 
			bge valid2
			bx lr
			
valid2		cmp r3, #0
			blt lower2
			
			add r11, r11, #10
			cmp r11, #2000
			movgt r11, #2000
			str r11, [r0, #CCR2]
			bx lr
			
lower2		sub r11, r11, #10
            cmp r11, #1000
            movlt r11, #1000
            str r11, [r0, #CCR2]
			bx lr
			endp


initGPIO	function
	
GPIO_Clocks	ldr r0, =RCC_AHB1ENR
			mov r1, #0x03 		; Enable GPIOA (Bit 0) and GPIOB (Bit 1) clocks
			str r1, [r0]
			
			ldr r0, =RCC_APB1ENR
			mov r1, #0x01		; Enable TIM2 clock
			str r1, [r0]
			
			ldr r0, =RCC_APB2ENR
			mov r1, #0x100
			str r1, [r0]
			
GPIO_PinSet	ldr r0, =GPIOA
			ldr r1, =0x2800F30A	; PA0,PA1=AF | PA4,PA6,PA7=Analog | PA13,PA14=SWD
			str r1, [r0, #GPIO_MODER]
			
			mov r1, #0x11
			str r1, [r0, #GPIO_AFRL]

			ldr r0, =GPIOB
			ldr r1, [r0, #GPIO_MODER]
			orr r1, r1, #0x03	; PB0=Analog (bits 1:0 = 11)
			str r1, [r0, #GPIO_MODER]
			
ADC1_Config	ldr r0, =ADC1
			ldr r1, [r0, #CR2]
			orr r1, r1, #1				; Turn on ADC1 (ADON, Bit 0)
			str r1, [r0, #CR2]
			
TIM2_Config	ldr r0, =TIM2
			
			ldr R1, =15 ;Prescaler = 83 -> 84 MHz / (83 + 1) = 1 MHz Timer Clock
			str R1, [R0, #PSC]

			ldr r1, =19999      ; 20,000 us = 20 ms period (50 Hz)
			str R1, [R0, #ARR]

			ldr r1, =1500       ; 1500 us = 1.5 ms pulse (90 deg center)
			str R1, [R0, #CCR1]
			str R1, [R0, #CCR2]

			ldr R1, =0x6868 ;Configure CCMR1: PWM Mode 1 + Preload Enable for CH2 (0x6800) & CH1 (0x0068)
			str R1, [R0, #CCMR1]

			mov R1, #0x11 ;Enable Channel 1 (Bit 0) and Channel 2 (Bit 4) outputs
			str R1, [R0, #CCER]     

			mov R1, #1 ;Force Update Generation (UG, Bit 0) so PSC and ARR load immediately
			str R1, [R0, #EGR]

			mov r1, #0x81
			str r1, [r0]
			
			bx lr
			endp
				
readInputs	function
read_PA4	ldr r0, =(ADC1 + SQR3)
			mov r1, #4				; ADC1 Channel 4 (PA4)
			str r1, [r0]

			ldr r0, =(ADC1 + CR2)
			ldr r1, [r0]
			orr r1, r1, #(1 << 30)	; SWSTART
			str r1, [r0]

wait_pa4	ldr r0, =(ADC1 + SR)
			ldr r1, [r0]
			tst r1, #(1 << 1)		;EOC
			beq wait_pa4

			ldr r0, =(ADC1 + DR)
			ldr r4, [r0]			; R4 = PA4 (0 to 4095)
			
read_PA6	ldr r0, =(ADC1 + SQR3)
			mov r1, #6				; ADC1 Channel 6 (PA6)
			str r1, [r0]

			ldr r0, =(ADC1 + CR2)
			ldr r1, [r0]
			orr r1, r1, #(1 << 30)	; SWSTART
			str r1, [r0]

wait_pa6	ldr r0, =(ADC1 + SR)
			ldr r1, [r0]
			tst r1, #(1 << 1)		;EOC
			beq wait_pa6

			ldr r0, =(ADC1 + DR)
			ldr r5, [r0]			; R5 = PA6 (0 to 4095)
			
read_PA7	ldr r0, =(ADC1 + SQR3)
			mov r1, #7				; ADC1 Channel 7 (PA7)
			str r1, [r0]

			ldr r0, =(ADC1 + CR2)
			ldr r1, [r0]
			orr r1, r1, #(1 << 30)	; SWSTART
			str r1, [r0]

wait_pa7	ldr r0, =(ADC1 + SR)
			ldr r1, [r0]
			tst r1, #(1 << 1)		;EOC
			beq wait_pa7

			ldr r0, =(ADC1 + DR)
			ldr r6, [r0]			; R6 = PA7 (0 to 4095)
			
read_PB0	ldr r0, =(ADC1 + SQR3)
			mov r1, #8				; ADC1 Channel 8 (PB0)
			str r1, [r0]

			ldr r0, =(ADC1 + CR2)
			ldr r1, [r0]
			orr r1, r1, #(1 << 30)	; SWSTART
			str r1, [r0]

wait_pb0	ldr r0, =(ADC1 + SR)
			ldr r1, [r0]
			tst r1, #(1 << 1)		;EOC
			beq wait_pb0

			ldr r0, =(ADC1 + DR)
			ldr r7, [r0]			; R7 = PB0 (0 to 4095)
			
			
			
			bx lr
			endp

initUART	function
			ldr r0, =RCC_APB2ENR
			ldr r1, [r0]
			orr r1, r1, #0x10		; Enable USART1 clock (Bit 4)
			str r1, [r0]

			ldr r0, =GPIOB
			ldr r1, [r0, #GPIO_MODER]
			bic r1, r1, #0x3000		; PB6=Alternate function (10)
			orr r1, r1, #0x2000
			str r1, [r0, #GPIO_MODER]

			ldr r1, [r0, #GPIO_AFRL]
			bic r1, r1, #0x0F000000	; PB6 alternate function = AF7
			orr r1, r1, #0x07000000
			str r1, [r0, #GPIO_AFRL]

			ldr r0, =USART1
			ldr r1, =0x008B			; 115200 baud with 16 MHz HSI
			str r1, [r0, #USART_BRR]
			ldr r1, =0x2008			; Enable USART1 and transmitter
			str r1, [r0, #USART_CR1]
			bx lr
			endp

uartSendChar	function
			push {r1-r3,lr}
			mov r2, r0
			ldr r1, =USART1
uart_tx_wait
			ldr r3, [r1, #USART_SR]
			tst r3, #0x80			; Wait until TXE is set
			beq uart_tx_wait
			str r2, [r1, #USART_DR]
			pop {r1-r3,lr}
			bx lr
			endp

uartSendDecimal	function
			push {r4-r5,lr}
			mov r4, r0
			mov r5, #0

			mov r2, #0
uart_thousands
			cmp r4, #1000
			blt uart_thousands_done
			sub r4, r4, #1000
			add r2, r2, #1
			b uart_thousands
uart_thousands_done
			cmp r2, #0
			beq uart_hundreds
			mov r5, #1
			add r0, r2, #48
			bl uartSendChar

uart_hundreds
			mov r2, #0
uart_hundreds_loop
			cmp r4, #100
			blt uart_hundreds_done
			sub r4, r4, #100
			add r2, r2, #1
			b uart_hundreds_loop
uart_hundreds_done
			cmp r2, #0
			beq uart_hundreds_suppress
			mov r5, #1
			add r0, r2, #48
			bl uartSendChar
			b uart_tens
uart_hundreds_suppress
			cmp r5, #0
			beq uart_tens
			mov r0, #48
			bl uartSendChar

uart_tens
			mov r2, #0
uart_tens_loop
			cmp r4, #10
			blt uart_tens_done
			sub r4, r4, #10
			add r2, r2, #1
			b uart_tens_loop
uart_tens_done
			cmp r2, #0
			beq uart_tens_suppress
			mov r5, #1
			add r0, r2, #48
			bl uartSendChar
			b uart_ones
uart_tens_suppress
			cmp r5, #0
			beq uart_ones
			mov r0, #48
			bl uartSendChar

uart_ones
			add r0, r4, #48
			bl uartSendChar
			pop {r4-r5,lr}
			bx lr
			endp

sendTelemetry	function
			push {lr}

			mov r0, r4
			bl uartSendDecimal
			mov r0, #44
			bl uartSendChar

			mov r0, r5
			bl uartSendDecimal
			mov r0, #44
			bl uartSendChar

			mov r0, r6
			bl uartSendDecimal
			mov r0, #44
			bl uartSendChar

			mov r0, r7
			bl uartSendDecimal
			mov r0, #44
			bl uartSendChar

			mov r0, r10
			sub r0, r0, #1000
			bl uartSendDecimal
			mov r0, #44
			bl uartSendChar

			mov r0, r11
			sub r0, r0, #1000
			bl uartSendDecimal
			mov r0, #10
			bl uartSendChar

			pop {lr}
			bx lr
			endp
				
delay		function
			ldr r0, =266667		; ~50 ms at 16 MHz (adjust higher to slow down)
delay_loop	subs r0, r0, #1
			bne delay_loop
			bx lr
			endp
				
			end