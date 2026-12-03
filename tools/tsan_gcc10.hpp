// Included before every file of a ThreadSanitizer build. libstdc++ 10 waits on
// the steady clock with pthread_cond_clockwait, which its TSan does not
// intercept: TSan then misses that the wait releases the mutex and reports
// double locks and races that do not exist. This selects the intercepted wait.
#pragma once
#include <cstddef>
#if defined(_GLIBCXX_RELEASE) && _GLIBCXX_RELEASE < 11
#undef _GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT
#endif
