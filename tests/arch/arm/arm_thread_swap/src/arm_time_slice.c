/*
 * Copyright The Zephyr Project Contributors
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/ztest.h>
#include <zephyr/interrupt_util.h>
#include <cmsis_core.h>

#if defined(CONFIG_TIMESLICING) && defined(CONFIG_SWAP_NONATOMIC)

#define BUSY_THREADS 2
#define STACK_SIZE   (512 + CONFIG_TEST_EXTRA_STACK_SIZE)

static K_THREAD_STACK_DEFINE(pend_stack, STACK_SIZE);
static K_THREAD_STACK_ARRAY_DEFINE(busy_stacks, BUSY_THREADS, STACK_SIZE);
static struct k_thread pend_thread;
static struct k_thread busy_threads[BUSY_THREADS];
static K_SEM_DEFINE(never, 0, 1);
static K_SEM_DEFINE(done, 0, 1);
static volatile uint32_t runs[BUSY_THREADS];
static volatile bool stop;
static unsigned int irq_line;

/* Lasts until the SysTick interrupt is pending, which then comes before the
 * PendSV exception that switches the threads.
 */
static void slow_isr(const void *arg)
{
	ARG_UNUSED(arg);

	while ((SCB->ICSR & SCB_ICSR_PENDSTSET_Msk) == 0) {
	}
}

static void pend(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	/* The switch to the next thread enables the interrupts again */
	(void)irq_lock();
	NVIC_SetPendingIRQ(irq_line);
	k_sem_take(&never, K_FOREVER);
}

static void busy(void *p1, void *p2, void *p3)
{
	const uint32_t start = k_cycle_get_32();
	const uint32_t limit = k_ms_to_cyc_ceil32(10 * CONFIG_TIMESLICE_SIZE + 100);
	volatile uint32_t *count = p1;

	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	while (!stop) {
		(*count)++;

		if (k_cycle_get_32() - start > limit) {
			stop = true;
			k_sem_give(&done);
		}
	}
}

/**
 * @brief Test that a thread has a time slice after an interrupted switch
 *
 * @details The context switch is not atomic. If the timer interrupt comes
 * after a thread has decided to pend, but before the switch, the thread that
 * runs next must still have a time slice. Otherwise, it never lets another
 * thread with the same priority run.
 */
ZTEST(arm_thread_swap, test_time_slice_after_interrupted_pend)
{
	irq_line = get_available_nvic_line(CONFIG_NUM_IRQS);
	arch_irq_connect_dynamic(irq_line, 0, slow_isr, NULL, 0);
	NVIC_ClearPendingIRQ(irq_line);
	NVIC_EnableIRQ(irq_line);
	k_sched_time_slice_set(20, 0);

	k_thread_create(&pend_thread, pend_stack, K_THREAD_STACK_SIZEOF(pend_stack), pend, NULL,
			NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);

	for (int i = 0; i < BUSY_THREADS; i++) {
		k_thread_create(&busy_threads[i], busy_stacks[i],
				K_THREAD_STACK_SIZEOF(busy_stacks[i]), busy, (void *)&runs[i], NULL,
				NULL, K_PRIO_PREEMPT(2), 0, K_NO_WAIT);
	}

	k_sem_take(&done, K_FOREVER);
	k_thread_abort(&pend_thread);

	for (int i = 0; i < BUSY_THREADS; i++) {
		k_thread_abort(&busy_threads[i]);
	}

	NVIC_DisableIRQ(irq_line);
	k_sched_time_slice_set(CONFIG_TIMESLICE_SIZE, CONFIG_TIMESLICE_PRIORITY);

	for (int i = 0; i < BUSY_THREADS; i++) {
		zassert_not_equal(runs[i], 0, "busy thread %d never ran", i);
	}
}

#endif /* CONFIG_TIMESLICING && CONFIG_SWAP_NONATOMIC */
