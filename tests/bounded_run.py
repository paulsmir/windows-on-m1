"""Run a test program that cannot loop on after its test.

A timeout in the parent ends nothing once the parent is killed: a mutated hash table looped on as an orphan
for seven hours. These limits belong to the child and survive exec, so the kernel ends it either way.
Processor time and not elapsed time: heavy.py stops test runs for as long as a timed bench run goes on. The
alarm is for a child that hangs without using the processor."""
import resource
import signal
import subprocess


def bounded_run(command, seconds=30, **options):
    def limits():
        resource.setrlimit(resource.RLIMIT_CPU, (seconds, seconds + 1))
        signal.alarm(3600)
    return subprocess.run(command, preexec_fn=limits, **options)
