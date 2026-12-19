/*
 * Read the two Mach interfaces used by common macOS CPU monitors:
 *   - host_processor_info(PROCESSOR_CPU_LOAD_INFO) for per-core ticks
 *   - host_statistics(HOST_CPU_LOAD_INFO) for aggregate ticks
 *
 * The X1E DVFS telemetry is printed beside them for cross-checking.
 */
#include <mach/host_info.h>
#include <mach/mach.h>
#include <mach/processor_info.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static uint32_t
tick_delta(natural_t current, natural_t previous)
{
	return (uint32_t)current - (uint32_t)previous;
}

static int
read_host_load(host_t host, host_cpu_load_info_data_t *info)
{
	mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;

	memset(info, 0, sizeof(*info));
	return host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)info, &count) == KERN_SUCCESS ? 0 : -1;
}

static double
host_usage_pct(const host_cpu_load_info_data_t *current,
    const host_cpu_load_info_data_t *previous)
{
	uint64_t user = tick_delta(current->cpu_ticks[CPU_STATE_USER],
	    previous->cpu_ticks[CPU_STATE_USER]);
	uint64_t system = tick_delta(current->cpu_ticks[CPU_STATE_SYSTEM],
	    previous->cpu_ticks[CPU_STATE_SYSTEM]);
	uint64_t nice = tick_delta(current->cpu_ticks[CPU_STATE_NICE],
	    previous->cpu_ticks[CPU_STATE_NICE]);
	uint64_t idle = tick_delta(current->cpu_ticks[CPU_STATE_IDLE],
	    previous->cpu_ticks[CPU_STATE_IDLE]);
	uint64_t total = user + system + nice + idle;

	return total ? ((double)(user + system + nice) * 100.0) / (double)total : -1.0;
}

static int
read_x1e_clusters(char *buffer, size_t size)
{
	size_t length = size - 1;

	if (sysctlbyname("debug.x1e_cpufreq_clusters", buffer, &length, NULL, 0) != 0) {
		return -1;
	}
	buffer[length < size ? length : size - 1] = '\0';
	return 0;
}

int
main(int argc, char **argv)
{
	host_t host = mach_host_self();
	int duration = argc > 1 ? atoi(argv[1]) : 20;
	int cores = 0;
	size_t cores_size = sizeof(cores);
	natural_t cpu_count = 0;
	mach_msg_type_number_t cpu_info_count = 0;
	processor_info_array_t cpu_info = NULL;
	host_cpu_load_info_data_t previous_host;

	if (duration < 1) {
		duration = 20;
	} else if (duration > 300) {
		duration = 300;
	}
	if (sysctlbyname("hw.ncpu", &cores, &cores_size, NULL, 0) != 0 || cores <= 0) {
		fprintf(stderr, "x1e-cpu-probe: cannot read hw.ncpu\n");
		return 1;
	}
	if (read_host_load(host, &previous_host) != 0 ||
	    host_processor_info(host, PROCESSOR_CPU_LOAD_INFO, &cpu_count, &cpu_info,
	    &cpu_info_count) != KERN_SUCCESS) {
		fprintf(stderr, "x1e-cpu-probe: Mach CPU counters unavailable\n");
		return 1;
	}

	printf("x1e-cpu-probe: cores=%d interval=1s duration=%ds\n", cores, duration);
	printf("Keep the Geekbench CPU benchmark running for the entire sampling window.\n");
	fflush(stdout);

	for (int sample = 1; sample <= duration; ++sample) {
		host_cpu_load_info_data_t current_host;
		natural_t current_count = 0;
		mach_msg_type_number_t current_info_count = 0;
		processor_info_array_t current_info = NULL;
		double sum_core_pct = 0.0;
		int measured_cores = 0;
		char x1e_clusters[256] = "unavailable";

		sleep(1);
		if (read_host_load(host, &current_host) != 0 ||
		    host_processor_info(host, PROCESSOR_CPU_LOAD_INFO, &current_count,
		    &current_info, &current_info_count) != KERN_SUCCESS) {
			fprintf(stderr, "x1e-cpu-probe: sample %d failed\n", sample);
			break;
		}

		printf("sample=%d total=%.1f%% cores[", sample,
		    host_usage_pct(&current_host, &previous_host));
		for (int i = 0; i < cores; ++i) {
			processor_cpu_load_info_t current =
			    (processor_cpu_load_info_t)&current_info[i * CPU_STATE_MAX];
			processor_cpu_load_info_t previous =
			    (processor_cpu_load_info_t)&cpu_info[i * CPU_STATE_MAX];
			uint64_t user = tick_delta(current->cpu_ticks[CPU_STATE_USER],
			    previous->cpu_ticks[CPU_STATE_USER]);
			uint64_t system = tick_delta(current->cpu_ticks[CPU_STATE_SYSTEM],
			    previous->cpu_ticks[CPU_STATE_SYSTEM]);
			uint64_t nice = tick_delta(current->cpu_ticks[CPU_STATE_NICE],
			    previous->cpu_ticks[CPU_STATE_NICE]);
			uint64_t idle = tick_delta(current->cpu_ticks[CPU_STATE_IDLE],
			    previous->cpu_ticks[CPU_STATE_IDLE]);
			uint64_t total = user + system + nice + idle;
			double pct = total ? ((double)(user + system + nice) * 100.0) / (double)total : -1.0;

			if (pct >= 0.0) {
				sum_core_pct += pct;
				measured_cores++;
			}
			printf("%s%.0f", i ? "," : "", pct);
		}
		printf("] avg=%.1f%% x1e_clusters=%s\n",
		    measured_cores ? sum_core_pct / measured_cores : -1.0,
		    read_x1e_clusters(x1e_clusters, sizeof(x1e_clusters)) == 0
		    ? x1e_clusters : "unavailable");
		fflush(stdout);

		vm_deallocate(mach_task_self(), (vm_address_t)cpu_info,
		    (vm_size_t)cpu_info_count * sizeof(integer_t));
		cpu_info = current_info;
		cpu_info_count = current_info_count;
		previous_host = current_host;
	}

	if (cpu_info != NULL) {
		vm_deallocate(mach_task_self(), (vm_address_t)cpu_info,
		    (vm_size_t)cpu_info_count * sizeof(integer_t));
	}
	mach_port_deallocate(mach_task_self(), host);
	return 0;
}
