			area Project, code, readonly
			export __main
RCC_AHB1ENR	equ 0x40023830 ;GPIO Clocks
RCC_APB1ENR	equ 0x40023840 ;TIM Clock
RCC_APB2ENR	equ 0x40023844 ;ADC Clock

GPIOA 		equ 0x40020000 ;GPIOA Base address
GPIOB        equ 0x40020400 ;GPIOB Base address
TIM2		equ 0x40000000 ;TIM2 Base address
ADC1		equ 0x40012000 ;ADC1 Base address
USART1       equ 0x40011000 ;USART1 Base address

;                     --- GPIO Register Offsets ---
GPIO_MODER  equ 0x00 ;GPIO Port Mode Register
GPIO_PUPDR  equ 0x0C ;GPIO Pull-up/Pull-down Register
GPIO_IDR    equ 0x10 ;GPIO Input Data Register
GPIO_ODR    equ 0x14 ;GPIO Output Data Register
GPIO_AFRL   equ 0x20 ;GPIO Alternate Function Low Register (Pins 0-7)
GPIO_AFRH   equ 0x24 ;GPIO Alternate Function High Register (Pins 8-15)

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
SMPR2       equ 0x10 ;ADC sample times for channels 0-9
SQR3    	equ 0x34 ;ADC Regular Sequence Register 3 (1st conversion channel)
DR      	equ 0x4C ;ADC Regular Data Register (12-bit result: 0-4095)

;                     --- USART1 Register Offsets ---
USART_SR    equ 0x00
USART_DR    equ 0x04
USART_BRR   equ 0x08
USART_CR1   equ 0x0C
USART_CR2   equ 0x10
USART_CR3   equ 0x14

__main		proc 
			
			
			
			mov r10, #500		; elevation command, 0-1000
			mov r11, #500		; azimuth command, 0-1000
			
			bl initGPIO
			
loop_read	bl readInputs		; Returns R4=PA2, R5=PA3, R6=PA4, R7=PA5

			bl updtServo1		;adjusts the elevation of the panel based on sensor values
			bl updtServo2		;adjusts the azimuth based on sensor values
			bl sendTelemetry
			bl delay50ms
			b loop_read
			
			endp
			



updtServo1  function
			ldr r0, =TIM2
			add r1, r4, r5	; total top 
			add r2, r6, r7	; total bottom
			subs r3, r1, r2	; top - bottom = (more up or down)
			
			mov r8, r3
			rsbmi r8, r8, #0	

			cmp r8, #200
			bge valid1
			bx lr
			
valid1		cmp r3, #0
			blt lower1
			
			add r10, r10, #10
			cmp r10, #1000
			movgt r10, #1000
			add r1, r10, #1000	; map command 0-1000 to 1-2 ms pulse
			str r1, [r0, #CCR1]
			bx lr

lower1		subs r10, r10, #10
			movlt r10, #0
			add r1, r10, #1000
			str r1, [r0, #CCR1]
			bx lr
			
			endp
				
updtServo2  function
			ldr r0, =TIM2
			add r1, r4, r6		; total left 
			add r2, r5, r7		; total right
			subs r3, r1, r2		; left - right = (more left or right)
			
			mov r8, r3
			rsbmi r8, r8, #0	; absolute value

			cmp r8, #200 		; chaecks to see if total difference is within threshold 
			bge valid2
			bx lr
			
valid2		cmp r3, #0
			blt lower2
			
			add r11, r11, #10
			cmp r11, #1000
			movgt r11, #1000
			add r1, r11, #1000	; map command 0-1000 to 1-2 ms pulse
			str r1, [r0, #CCR2]
			bx lr
			
lower2		subs r11, r11, #10
			movlt r11, #0
			add r1, r11, #1000
			str r1, [r0, #CCR2]
			bx lr
			endp


initGPIO	function
	
GPIO_Clocks	ldr r0, =RCC_AHB1ENR
			ldr r1, [r0]
			orr r1, r1, #0x03		; GPIOA and GPIOB
			str r1, [r0]

			ldr r0, =RCC_APB1ENR
			ldr r1, [r0]
			orr r1, r1, #0x01		; TIM2
			str r1, [r0]

			ldr r0, =RCC_APB2ENR
			ldr r1, [r0]
			orr r1, r1, #0x110		; USART1 and ADC1
			str r1, [r0]
			
GPIO_PinSet	ldr r0, =GPIOA
			ldr r1, [r0, #GPIO_MODER]
			ldr r2, =0x00000FFF
			bic r1, r1, r2
			ldr r2, =0x00000FFA		; PA0/PA1 AF, PA2-PA5 analog
			orr r1, r1, r2
			str r1, [r0, #GPIO_MODER]
			
			ldr r1, [r0, #GPIO_AFRL]
			bic r1, r1, #0xFF
			orr r1, r1, #0x11		; PA0/PA1 AF1: TIM2 CH1/CH2
			str r1, [r0, #GPIO_AFRL]

			ldr r0, =GPIOB
			ldr r1, [r0, #GPIO_MODER]
			bic r1, r1, #0x3000
			orr r1, r1, #0x2000		; PB6 alternate function mode
			str r1, [r0, #GPIO_MODER]
			ldr r1, [r0, #GPIO_AFRL]
			ldr r2, =0x0F000000
			bic r1, r1, r2
			ldr r2, =0x07000000		; PB6 AF7: USART1 TX
			orr r1, r1, r2
			str r1, [r0, #GPIO_AFRL]
			
ADC1_Config	ldr r0, =ADC1
			ldr r1, [r0, #SMPR2]
			ldr r2, =0x0003FFC0		; long sample time for ADC channels 2-5
			orr r1, r1, r2
			str r1, [r0, #SMPR2]
			ldr r1, [r0, #CR2]
			orr r1, r1, #1				; Turn on ADC1 (ADON, Bit 0)
			str r1, [r0, #CR2]

USART1_Config
			ldr r0, =USART1
			mov r1, #0
			str r1, [r0, #USART_CR1]
			str r1, [r0, #USART_CR2]
			str r1, [r0, #USART_CR3]
			mov r1, #139				; 16 MHz PCLK2 / 115200 baud
			str r1, [r0, #USART_BRR]
			ldr r1, =0x2008				; USART enable, transmitter enable, 8N1
			str r1, [r0, #USART_CR1]
			
TIM2_Config	ldr r0, =TIM2
			
			mov R1, #15 ;16 MHz HSI timer clock / (15 + 1) = 1 MHz
			str R1, [R0, #PSC]

			ldr R1, =19999 ;1 MHz / 20000 = 50 Hz servo PWM
			str R1, [R0, #ARR]

			mov R1, #1500 ;center position: 1.5 ms pulse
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

sendTelemetry function
			push {r4, lr}
			mov r0, r4
			bl sendNumber
			mov r0, #44
			bl uartPutChar
			mov r0, r5
			bl sendNumber
			mov r0, #44
			bl uartPutChar
			mov r0, r6
			bl sendNumber
			mov r0, #44
			bl uartPutChar
			mov r0, r7
			bl sendNumber
			mov r0, #44
			bl uartPutChar
			mov r0, r10
			bl sendNumber
			mov r0, #44
			bl uartPutChar
			mov r0, r11
			bl sendNumber
			mov r0, #10
			bl uartPutChar
			pop {r4, pc}
			endp

sendNumber function
			push {r1-r3, lr}
			mov r1, #10
			mov r12, #0

numberDivide
			udiv r2, r0, r1
			mls r3, r2, r1, r0
			push {r3}
			add r12, r12, #1
			mov r0, r2
			cmp r0, #0
			bne numberDivide

numberOutput
			pop {r0}
			add r0, r0, #48
			bl uartPutChar
			subs r12, r12, #1
			bne numberOutput

			pop {r1-r3, lr}
			bx lr
			endp

uartPutChar function
			ldr r1, =USART1
uartWaitTx
			ldr r2, [r1, #USART_SR]
			tst r2, #0x80			; TXE
			beq uartWaitTx
			str r0, [r1, #USART_DR]
			bx lr
			endp

delay50ms function
			ldr r0, =266000			; approximate delay at 16 MHz HSI
delayLoop
			subs r0, r0, #1
			bne delayLoop
			bx lr
			endp
				
readInputs	function
read_PA2	ldr r0, =(ADC1 + SQR3)
			mov r1, #2
			str r1, [r0]

			ldr r0, =(ADC1 + CR2)
			ldr r1, [r0]
			orr r1, r1, #(1 << 30)	; SWSTART
			str r1, [r0]

wait_pa2	ldr r0, =(ADC1 + SR)
			ldr r1, [r0]
			tst r1, #(1 << 1)		;EOC
			beq wait_pa2

			ldr r0, =(ADC1 + DR)
			ldr r4, [r0]			; R4 = PA2 (0 to 4095)
			
read_PA3	ldr r0, =(ADC1 + SQR3)
			mov r1, #3
			str r1, [r0]

			ldr r0, =(ADC1 + CR2)
			ldr r1, [r0]
			orr r1, r1, #(1 << 30)	; SWSTART
			str r1, [r0]

wait_pa3	ldr r0, =(ADC1 + SR)
			ldr r1, [r0]
			tst r1, #(1 << 1)		;EOC
			beq wait_pa3

			ldr r0, =(ADC1 + DR)
			ldr r5, [r0]			; R5 = PA3 (0 to 4095)
			
read_PA4	ldr r0, =(ADC1 + SQR3)
			mov r1, #4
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
			ldr r6, [r0]			; R6 = PA4 (0 to 4095)
			
read_PA5	ldr r0, =(ADC1 + SQR3)
			mov r1, #5
			str r1, [r0]

			ldr r0, =(ADC1 + CR2)
			ldr r1, [r0]
			orr r1, r1, #(1 << 30)	; SWSTART
			str r1, [r0]

wait_pa5	ldr r0, =(ADC1 + SR)
			ldr r1, [r0]
			tst r1, #(1 << 1)		;EOC
			beq wait_pa5

			ldr r0, =(ADC1 + DR)
			ldr r7, [r0]			; R7 = PA5 (0 to 4095)
			
			
			
			bx lr
			endp
			end