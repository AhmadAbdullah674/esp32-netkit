# 02_tasks

Two tasks on different CPU cores exchange messages through a queue and share one counter protected by a mutex. Uses the `osal` component (tasks, queue, mutex, sleep) and `diag` (heap and stack statistics every 5 seconds).

```
producer (core 1) --queue--> consumer (core 0)
```

## Run

```bash
. ../../env.sh
idf.py set-target esp32        # first time only
idf.py -p /dev/tty.usbserial-0001 flash monitor
```

## Expected output

```
consumer on core 0 got #0 from core 1 (shared_count=1)
consumer on core 0 got #1 from core 1 (shared_count=4)
consumer on core 0 got #2 from core 1 (shared_count=6)
...
[diag] heap free=296960 min=292728 largest_block=163840 (bytes)
[diag]   producer         core=1   prio=5  stack_free=3596
[diag]   consumer         core=0   prio=5  stack_free=3424
[diag]   diag             core=any prio=1  stack_free=2372
```

`shared_count` rises by 2 per message: once in the producer, once in the consumer.

`stack_free` is the least stack a task has ever had left, in bytes. Both tasks were given 4096 and use about 600, so their stacks could be made smaller.

## Things to try

- Change the core numbers in `osal_task_create()` and watch the log.
- Remove the `osal_sleep_ms(500)` in the producer: the queue fills and the producer blocks until the consumer catches up.
- Give one task a higher priority.
