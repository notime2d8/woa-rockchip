#include "driver.h"

static ULONG Pl330DmaDebugLevel = 100;
static ULONG Pl330DmaDebugCatagories = DBG_INIT || DBG_PNP || DBG_IOCTL;

void ReadDmacConfiguration(PPL330DMA_CONTEXT pDevice) {
	const UINT32 crd = read32(pDevice, CRD);
	const UINT32 cr0 = read32(pDevice, CR0);
	UINT32 val;

	/* No interrupt is connected yet */
	KeInitializeSpinLock(&pDevice->DbgLock);

	val = crd >> CRD_DATA_WIDTH_SHIFT;
	val &= CRD_DATA_WIDTH_MASK;
	pDevice->Config.DataBusWidth = 8 * (1 << val);

	val = crd >> CRD_DATA_BUFF_SHIFT;
	val &= CRD_DATA_BUFF_MASK;
	pDevice->Config.DataBufDepth = val + 1;

	val = cr0 >> CR0_NUM_CHANS_SHIFT;
	val &= CR0_NUM_CHANS_MASK;
	val += 1;
	pDevice->Config.NumChan = val;

	val = cr0;
	if (val & CR0_PERIPH_REQ_SET) {
		val = (val >> CR0_NUM_PERIPH_SHIFT) & CR0_NUM_PERIPH_MASK;
		val += 1;
		pDevice->Config.NumPeripherals = val;
		pDevice->Config.PeripheralNS = read32(pDevice, CR4);
	}
	else {
		pDevice->Config.NumPeripherals = 0;
	}

	val = cr0;
	if (val & CR0_BOOT_MAN_NS)
		pDevice->Config.Mode |= DMAC_MODE_NS;
	else
		pDevice->Config.Mode &= ~DMAC_MODE_NS;

	val = cr0 >> CR0_NUM_EVENTS_SHIFT;
	val &= CR0_NUM_EVENTS_MASK;
	val += 1;
	pDevice->Config.NumEvents = val;

	pDevice->Config.IrqNS = read32(pDevice, CR3);

	Pl330DmaPrint(DEBUG_LEVEL_INFO, DBG_INIT,
		"%s Data Width: %d, Channels: %d\n", __func__, pDevice->Config.DataBusWidth, pDevice->Config.NumChan);
}

static void _handle_faults(PPL330DMA_CONTEXT pDevice);
static inline UINT32 _state(PPL330DMA_THREAD Thread);

BOOLEAN pl330_dma_irq(WDFINTERRUPT Interrupt, ULONG MessageID) {
	UNREFERENCED_PARAMETER(MessageID);
	Pl330DmaPrint(DEBUG_LEVEL_INFO, DBG_INIT,
		"%s %d\n", __func__, MessageID);

	WDFDEVICE FxDevice = WdfInterruptGetDevice(Interrupt);
	PPL330DMA_CONTEXT pDevice = GetDeviceContext(FxDevice);

	_handle_faults(pDevice);

	BOOLEAN queueDPC = FALSE;

	UINT32 val = read32(pDevice, ES);
	pDevice->irqLastEvents = val;
	for (UINT32 ev = 0; ev < pDevice->Config.NumEvents; ev++) {
		if (val & (1 << ev)) { /* Event occurred */
			Pl330DmaPrint(DEBUG_LEVEL_ERROR, DBG_IOCTL, "Event on channel %d\n", ev);

			UINT32 intEn = read32(pDevice, INTEN);
			if (intEn & (1 << ev)) {
				write32(pDevice, INTCLR, (1 << ev)); //Clear the event

				queueDPC = TRUE;
			}
		}
	}

	if (queueDPC) {
		WdfInterruptQueueDpcForIsr(Interrupt);
	}

	return TRUE;
}

void pl330_dma_dpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject) {
	UNREFERENCED_PARAMETER(AssociatedObject);

	WDFDEVICE Device = WdfInterruptGetDevice(Interrupt);
	PPL330DMA_CONTEXT pDevice = GetDeviceContext(Device);

	UINT32 val = pDevice->irqLastEvents;
	/* event n belongs to channel n; there can be more events than channels */
	for (UINT32 ev = 0; ev < pDevice->Config.NumEvents && ev < pDevice->Config.NumChan; ev++) {
		if (val & (1 << ev)) { /* Event occurred */
			PPL330DMA_THREAD Thread = &pDevice->Channels[ev];
			for (int regEv = 0; regEv < MAX_NOTIF_EVENTS; regEv++) {
				if (Thread->registeredCallbacks[regEv].InUse) {
					Thread->registeredCallbacks[regEv].NotificationCallback(Thread->registeredCallbacks[regEv].CallbackContext);
				}
			}
		}
	}
}

/* Returns Time-Out */
static NTSTATUS UntilDmacIdle(PPL330DMA_THREAD Thread)
{
	PPL330DMA_CONTEXT pDevice = Thread->Device;
	UINT32 timeout_us = 5 * 1000; // 5 ms

	LARGE_INTEGER StartTime;
	KeQuerySystemTimePrecise(&StartTime);

	for (;;) {
		/* Until Manager is Idle */
		if (!(read32(pDevice, DBGSTATUS) & DBG_BUSY))
			return STATUS_SUCCESS;

		YieldProcessor();

		LARGE_INTEGER CurrentTime;
		KeQuerySystemTimePrecise(&CurrentTime);

		if (((CurrentTime.QuadPart - StartTime.QuadPart) / 10) > timeout_us) {
			return STATUS_IO_TIMEOUT;
		}
	}
}

/*
 * Any IRQL. One set of debug registers for every channel and for the
 * interrupt handler. FALSE when the DMAC is still busy with the last
 * instruction. Nothing is sent to a thread that is in none of the states.
 */
static BOOLEAN _send_DBGINSN(
	PPL330DMA_THREAD Thread,
	UINT8 insn[],
	BOOLEAN AsManager,
	UINT32 states
) {
	PPL330DMA_CONTEXT pDevice = Thread->Device;
	BOOLEAN idle;
	UINT32 val;
	KIRQL irql;

	KeRaiseIrql(HIGH_LEVEL, &irql);
	KeAcquireSpinLockAtDpcLevel(&pDevice->DbgLock);

	idle = !(read32(pDevice, DBGSTATUS) & DBG_BUSY);
	if (idle && (_state(Thread) & states)) {
		val = (insn[0] << 16) | (insn[1] << 24);
		if (!AsManager) {
			val |= (1 << 0);
			val |= (Thread->Id << 8); /* Channel Number */
		}
		write32(pDevice, DBGINST0, val);

		val = *((UINT32*)&insn[2]);
		write32(pDevice, DBGINST1, val);

		/* Get going */
		write32(pDevice, DBGCMD, 0);
	}

	KeReleaseSpinLockFromDpcLevel(&pDevice->DbgLock);
	KeLowerIrql(irql);
	return idle;
}

/* DmaLock held */
static inline BOOLEAN _execute_DBGINSN(
	PPL330DMA_THREAD Thread,
	UINT8 insn[],
	BOOLEAN AsManager
) {
	Pl330DmaPrint(DEBUG_LEVEL_INFO, DBG_INIT,
		"%s: entry\n", __func__);

	/* Again only when the interrupt handler came in between */
	do {
		if (!NT_SUCCESS(UntilDmacIdle(Thread))) {
			Pl330DmaPrint(DEBUG_LEVEL_ERROR, DBG_INIT,
				"DMAC halted!\n");
			return FALSE;
		}
	} while (!_send_DBGINSN(Thread, insn, AsManager, 0xFFFFFFFF));
	return TRUE;
}

static inline BOOLEAN IsManager(PPL330DMA_THREAD Thread)
{
	return Thread->Device->Manager == Thread;
}

/* If manager of the thread is in Non-Secure mode */
static inline BOOLEAN _manager_ns(PPL330DMA_THREAD Thread)
{
	return (Thread->Device->Config.Mode & DMAC_MODE_NS) ? TRUE : FALSE;
}

static inline UINT32 GetRevision(UINT32 periph_id)
{
	return (periph_id >> PERIPH_REV_SHIFT) & PERIPH_REV_MASK;
}

static inline UINT32 _state(PPL330DMA_THREAD Thread)
{
	PPL330DMA_CONTEXT pDevice = Thread->Device;
	UINT32 val;

	if (IsManager(Thread))
		val = read32(pDevice, DS) & 0xf;
	else
		val = read32(pDevice, CS(Thread->Id)) & 0xf;

	switch (val) {
	case DS_ST_STOP:
		return PL330_STATE_STOPPED;
	case DS_ST_EXEC:
		return PL330_STATE_EXECUTING;
	case DS_ST_CMISS:
		return PL330_STATE_CACHEMISS;
	case DS_ST_UPDTPC:
		return PL330_STATE_UPDTPC;
	case DS_ST_WFE:
		return PL330_STATE_WFE;
	case DS_ST_FAULT:
		return PL330_STATE_FAULTING;
	case DS_ST_ATBRR:
		if (IsManager(Thread))
			return PL330_STATE_INVALID;
		else
			return PL330_STATE_ATBARRIER;
	case DS_ST_QBUSY:
		if (IsManager(Thread))
			return PL330_STATE_INVALID;
		else
			return PL330_STATE_QUEUEBUSY;
	case DS_ST_WFP:
		if (IsManager(Thread))
			return PL330_STATE_INVALID;
		else
			return PL330_STATE_WFP;
	case DS_ST_KILL:
		if (IsManager(Thread))
			return PL330_STATE_INVALID;
		else
			return PL330_STATE_KILLING;
	case DS_ST_CMPLT:
		if (IsManager(Thread))
			return PL330_STATE_INVALID;
		else
			return PL330_STATE_COMPLETING;
	case DS_ST_FLTCMP:
		if (IsManager(Thread))
			return PL330_STATE_INVALID;
		else
			return PL330_STATE_FAULT_COMPLETING;
	default:
		return PL330_STATE_INVALID;
	}
}

/* In the interrupt handler: DMAKILL to a faulting thread, 50 us at most. */
static void _kill_faulting(PPL330DMA_THREAD Thread)
{
	UINT8 insn[6] = { 0, 0, 0, 0, 0, 0 };

	_emit_KILL(0, insn);
	for (int i = 0; i < 50; i++) {
		/* A channel completes its bus accesses first, then takes the kill */
		if (!(_state(Thread) & (PL330_STATE_FAULTING | PL330_STATE_FAULT_COMPLETING)))
			return;
		(void)_send_DBGINSN(Thread, insn, IsManager(Thread), PL330_STATE_FAULTING);
		KeStallExecutionProcessor(1);
	}
}

/*
 * In the interrupt handler. A faulting thread keeps the abort interrupt
 * asserted until it is killed, and nothing else masks it. DmaLock may be held
 * by the code this interrupted, so the bookkeeping is left to the next stop
 * or start (Faulted). A thread that is not done in time interrupts again.
 */
static void _handle_faults(PPL330DMA_CONTEXT pDevice)
{
	UINT32 val;

	if (read32(pDevice, FSM) & 0x1) {
		if (!InterlockedExchange(&pDevice->Manager->Faulted, TRUE))
			DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
				DRIVERNAME "manager fault, FTRD 0x%x DPC 0x%x\n",
				read32(pDevice, FTM), read32(pDevice, DPC));
		_kill_faulting(pDevice->Manager);

		/* The channel of a DMAGO that failed counts as running */
		for (UINT32 i = 0; i < pDevice->Config.NumChan; i++) {
			if (_state(&pDevice->Channels[i]) == PL330_STATE_STOPPED)
				InterlockedExchange(&pDevice->Channels[i].Faulted, TRUE);
		}
	}
	else {
		InterlockedExchange(&pDevice->Manager->Faulted, FALSE);
	}

	val = read32(pDevice, FSC) & ((1 << pDevice->Config.NumChan) - 1);
	for (UINT32 i = 0; i < pDevice->Config.NumChan; i++) {
		if (!(val & (1 << i)))
			continue;
		if (!InterlockedExchange(&pDevice->Channels[i].Faulted, TRUE))
			DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
				DRIVERNAME "channel %u fault, FTR 0x%x CS 0x%x CPC 0x%x\n",
				i, read32(pDevice, FTC(i)), read32(pDevice, CS(i)), read32(pDevice, CPC(i)));
		_kill_faulting(&pDevice->Channels[i]);
	}
}

/* Waits, 5 ms at most, until the thread is in one of the states. */
static BOOLEAN _wait_state(PPL330DMA_THREAD Thread, UINT32 states)
{
	for (int i = 0; i < 5000; i++) {
		if (_state(Thread) & states)
			return TRUE;
		KeStallExecutionProcessor(1);
	}
	return FALSE;
}

/*
 * DmaLock held. TRUE once the channel has stopped: only then may its buffer
 * and its microcode be used for something else. Otherwise the channel stays
 * marked as running, so that nobody gets it.
 */
static BOOLEAN _stop_locked(PPL330DMA_THREAD Thread)
{
	PPL330DMA_CONTEXT pDevice = Thread->Device;
	UINT8 insn[6] = { 0, 0, 0, 0, 0, 0 };
	BOOLEAN stopped = FALSE;

	if (_state(Thread) == PL330_STATE_FAULT_COMPLETING)
		(void)_wait_state(Thread, PL330_STATE_FAULTING | PL330_STATE_KILLING);

	for (int tries = 0; tries < 2 && !stopped; tries++) {
		/* Nothing to send when it is on its way already */
		if (!(_state(Thread) & (PL330_STATE_COMPLETING | PL330_STATE_KILLING | PL330_STATE_STOPPED))) {
			_emit_KILL(0, insn);
			(void)_execute_DBGINSN(Thread, insn, IsManager(Thread));
		}
		stopped = _wait_state(Thread, PL330_STATE_STOPPED);
	}

	/* Stop generating interrupts for SEV, and clear the event */
	write32(pDevice, INTEN, read32(pDevice, INTEN) & ~(1 << Thread->ev));
	write32(pDevice, INTCLR, 1 << Thread->ev);

	if (!stopped) {
		Pl330DmaPrint(DEBUG_LEVEL_ERROR, DBG_IOCTL,
			"channel %d did not stop, state 0x%x\n", Thread->Id, _state(Thread));
		return FALSE;
	}

	InterlockedExchange(&Thread->Faulted, FALSE);
	Thread->ReqRunning = FALSE;
	return TRUE;
}

void _stop(PPL330DMA_THREAD Thread)
{
	KIRQL irql;

	KeAcquireSpinLock(&Thread->Device->DmaLock, &irql);
	(void)_stop_locked(Thread);
	KeReleaseSpinLock(&Thread->Device->DmaLock, irql);
}

/* Start doing req 'idx' of thread 'Thread' */
static BOOLEAN _trigger(PPL330DMA_THREAD Thread)
{
	PPL330DMA_CONTEXT pDevice = Thread->Device;
	PPL330DMA_REQ pReq;
	struct _arg_GO go;
	unsigned ns;
	UINT8 insn[6] = { 0, 0, 0, 0, 0, 0 };

	/* Return if already ACTIVE */
	if (_state(Thread) != PL330_STATE_STOPPED)
		return TRUE;

	pReq = &Thread->Req[0];

	/* Return if req is running */
	if (Thread->ReqRunning)
		return TRUE;

	ns = 1; //Always Non-Secure

	/* See 'Abort Sources' point-4 at Page 2-25 */
	if (_manager_ns(Thread) && !ns)
		Pl330DmaPrint(DEBUG_LEVEL_INFO, DBG_IOCTL,
			"%s:%d Recipe for ABORT!\n",
			__func__, __LINE__);

	go.chan = Thread->Id;
	go.addr = pReq->MCbus.LowPart;
	go.ns = ns;
	Pl330DmaPrint(DEBUG_LEVEL_INFO, DBG_IOCTL,
		"%s: GO id %d, Addr 0x%x, NS %d\n", __func__, go.chan, go.addr, go.ns);
	_emit_GO(0, insn, &go);

	/* Set to generate interrupts for SEV */
	write32(pDevice, INTEN, read32(pDevice, INTEN) | (1 << Thread->ev));

	/* The microcode is write-combined memory (threads.c): make it reach
	 * memory before the PL330 fetches it. */
	__dsb(_ARM64_BARRIER_SY);

	/* Only manager can execute GO */
	if (!_execute_DBGINSN(Thread, insn, TRUE))
		return FALSE;

	Thread->ReqRunning = TRUE;

	return TRUE;
}

BOOLEAN _start(PPL330DMA_THREAD Thread)
{
	BOOLEAN started;
	KIRQL irql;

	KeAcquireSpinLock(&Thread->Device->DmaLock, &irql);
	if (Thread->Faulted || (_state(Thread) != PL330_STATE_STOPPED && !Thread->ReqRunning)) {
		/*
		 * Nobody's transfer any more, but still active: it would go on
		 * with the addresses of a buffer that is gone. Stop it first.
		 * Or it ended in a fault, and still counts as running.
		 */
		started = _stop_locked(Thread) && _trigger(Thread);
	}
	else {
		started = _trigger(Thread);
	}
	KeReleaseSpinLock(&Thread->Device->DmaLock, irql);
	return started;
}
