/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "CriticalSection.h"


CriticalSection::CriticalSection() noexcept
{
	InitializeCriticalSection(&mtx);
}


CriticalSection::~CriticalSection()
{
	DeleteCriticalSection(&mtx);
}


void CriticalSection::lock()
{
	EnterCriticalSection(&mtx);
}


bool CriticalSection::try_lock() noexcept
{
	return TryEnterCriticalSection(&mtx);
}


void CriticalSection::unlock()
{
	LeaveCriticalSection(&mtx);
}



void win_signal::wait(std::uint32_t ticket)
{
	AcquireSRWLockExclusive(&lock);
	++sleepers;
	while (count.load() == ticket)
		SleepConditionVariableSRW(&changed, &lock, INFINITE, 0);
	--sleepers;
	ReleaseSRWLockExclusive(&lock);
}

void win_signal::notify(int threads)
{
	AcquireSRWLockExclusive(&lock);
	count.fetch_add(1);
	const int asleep = sleepers;
	ReleaseSRWLockExclusive(&lock);

	if (threads >= asleep) {
		if (asleep > 0)
			WakeAllConditionVariable(&changed);
		return;
	}
	for (int i = 0; i < threads; ++i)
		WakeConditionVariable(&changed);
}
