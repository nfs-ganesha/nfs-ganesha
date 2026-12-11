/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * vim:noexpandtab:shiftwidth=8:tabstop=8:
 *
 * Copyright 2025 Google LLC
 * Contributor : Roy Babayov  roybabayov@google.com
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
 * 02110-1301 USA
 *
 * ---------------------------------------
 */

/**
 * @file prometheus_exposer.cc
 * @author Roy Babayov <roybabayov@google.com>
 * @brief Prometheus client that exposes HTTP interface for metrics scraping.
 */
#include <arpa/inet.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <streambuf>
#include <mutex>
#include <string_view>

#include <urcu-bp.h>

#if __has_include(<sys/sdt.h>)
#include <sys/sdt.h>
#endif

extern "C" {
#include "fsal.h"
#include "gsh_config.h"
#include "log.h"
}

#include <vector>
#include <map>

#ifdef HAVE_PROCPS
#include <proc/readproc.h>
#endif

#include <sys/time.h>
#include "prometheus_exposer.h"
#include "dynamic_metrics.h"
#include "nfs_core.h"
#include "nfs_metrics.h"

#ifdef USE_MONITORING

#define PERROR(MESSAGE)                                                    \
	fprintf(stderr, "[%s:%d] %s: %s\n", __FILE__, __LINE__, (MESSAGE), \
		strerror(errno))
#define PFATAL(MESSAGE) (PERROR(MESSAGE), abort())
#define PEXIT(MESSAGE) (PERROR(MESSAGE), exit(1))

static const char kStatus[] = "status";
static const char kSuccess[] = "success";
static const char kFailure[] = "failure";

using MetricFamily = prometheus::MetricFamily;
using MetricFamilies = std::vector<MetricFamily>;
using MonitoringLabels = std::map<std::string, std::string>;

static bool valid_monitoring_label_name(std::string_view name)
{
	constexpr auto characters =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";

	return !name.empty() && (name.front() < '0' || name.front() > '9') &&
	       name.find_first_not_of(characters) == std::string_view::npos &&
	       name.substr(0, 2) != "__" && name != "le" && name != "quantile";
}

static MonitoringLabels read_monitoring_labels(const char *configured)
{
	MonitoringLabels labels;

	if (configured == nullptr || *configured == '\0')
		return labels;

	std::string_view remaining(configured);
	while (true) {
		const auto comma = remaining.find(',');
		const auto entry = remaining.substr(0, comma);
		const auto equals = entry.find('=');
		const auto name = entry.substr(0, equals);

		if (equals == std::string_view::npos ||
		    !valid_monitoring_label_name(name) ||
		    !labels.emplace(name, entry.substr(equals + 1)).second) {
			LogWarn(COMPONENT_MAIN,
				"Ignoring invalid Monitoring_Labels");
			return {};
		}

		if (comma == std::string_view::npos)
			return labels;
		remaining.remove_prefix(comma + 1);
	}
}

static void add_monitoring_labels(MetricFamily &family,
				  const MonitoringLabels &labels)
{
	if (labels.empty())
		return;

	for (auto &metric : family.metric) {
		for (const auto &label : labels) {
			const bool exists = std::any_of(
				metric.label.begin(), metric.label.end(),
				[&label](const auto &existing) {
					return existing.name == label.first;
				});
			if (!exists)
				metric.label.push_back(
					{ label.first, label.second });
		}
	}
}

namespace ganesha_monitoring
{

/* streambuf wrapper for sending into a socket */
template <std::size_t size = 4096>
class SocketStreambuf : public std::streambuf {
    public:
	explicit SocketStreambuf(int socket_fd)
		: socket_fd_(socket_fd)
	{
		setp(buffer_.data(), buffer_.data() + buffer_.size());
	}

	bool was_aborted()
	{
		return aborted_;
	}

	void safe_close(const int fd)
	{
		std::lock_guard<std::mutex> lock(socket_mutex_);
		close(fd);
		closed_ = true;
	}

    protected:
	/* Flushes buffer to socket */
	int overflow(int ch) override
	{
		if (pptr() == epptr()) {
			/* Buffer is full, flush it */
			if (sync())
				return traits_type::eof();
		}
		if (ch != traits_type::eof()) {
			/* Store incoming character */
			*pptr() = static_cast<char>(ch);
			pbump(1);
		}
		return ch;
	}

	/* Sends buffer to socket (blocking) and clears it */
	int sync() override
	{
		std::lock_guard<std::mutex> lock(socket_mutex_);

		if (closed_ || aborted_)
			return -1;
		const std::size_t bytes_count = pptr() - pbase();
		if (bytes_count > 0) {
			/* Try to send buffer */
			std::size_t bytes_sent = 0;
			while (bytes_sent < bytes_count) {
				const ssize_t result = TEMP_FAILURE_RETRY(
					send(socket_fd_, pbase() + bytes_sent,
					     bytes_count - bytes_sent, 0));
				if (result < 0) {
					PERROR("Could not send metrics, aborting");
					aborted_ = true;
					return -1;
				}
				bytes_sent += result;
			}
		}
		/* Clear buffer */
		pbump(-bytes_count);
		return 0;
	}

    private:
	const int socket_fd_;
	bool aborted_ = false;
	std::mutex socket_mutex_;
	bool closed_ = false;
	std::array<char, size> buffer_{};

	// Delete copy/move constructor/assignment
	SocketStreambuf(const SocketStreambuf &) = delete;
	SocketStreambuf &operator=(const SocketStreambuf &) = delete;
	SocketStreambuf(SocketStreambuf &&) = delete;
	SocketStreambuf &operator=(SocketStreambuf &&) = delete;
};

static bool is_metric_empty(prometheus::Metric::Type type,
			    prometheus::ClientMetric &metric)
{
	switch (type) {
	case prometheus::Metric::Type::Counter:
		return metric.counter.value == 0.0;
	case prometheus::Metric::Type::Summary:
		return metric.summary.sample_count == 0;
	case prometheus::Metric::Type::Histogram:
		return metric.histogram.sample_count == 0;
	default:
		return false;
	}
}

// Restructuring metric names by adding the "nfs_" prefix while
// performing specific substitutions:
// - Replaces double underscores "__" with a single underscore "_"
// - Changes "mdcache_cache" to "mdcache"
// - Converts "nfsv4" to "v4"
// Returns a new MetricFamilies object with the renamed metric family
#ifndef LEGACY_METRICS
static MetricFamilies rename_metric_names(MetricFamilies Families)
{
	// Cleaned hidden chars. Order matters: replace specific
	// phrases before generic "__".
	static constexpr
		std::array<std::pair<std::string_view, std::string_view>, 2>
			replacements = { { { "mdcache_cache", "mdcache" },
					   { "nfsv4", "v4" } } };

	MetricFamilies latest_families;
	latest_families.reserve(Families.size());

	for (const auto &family : Families) {
		// 1. Start with the required prefix
		std::string new_name = family.name;
		if (family.name.rfind("nfs_", 0) != 0)
			new_name.insert(0, "nfs_");

		// 2. Perform substitutions on the combined string
		for (const auto &[from, to] : replacements) {
			size_t pos = new_name.find(from);
			while (pos != std::string::npos) {
				new_name.replace(pos, from.size(), to);
				pos = new_name.find(from, pos + to.size());
			}
		}

		// 3. Single pass to collapse all "__" to "_"
		size_t pos = new_name.find("__");
		while (pos != std::string::npos) {
			new_name.replace(pos, 2, "_");
			pos = new_name.find("__", pos);
		}

		// 4. Move the family out of the input vector
		//    and swap in the new name
		MetricFamily mf;
		mf = std::move(family);
		mf.name = std::move(new_name);

		latest_families.push_back(std::move(mf));
	}

	return latest_families;
}
#endif

// Removes empty metrics from family
// Most metrics are empty or rarly used (for example consider
// nfsv4__op_latency_bucket{op="REMOVEXATTR",status="NFS4ERR_REPLAY"})
// Significantly reduces the amount of data transferred to the Prometheus
// server from MBs to KBs
static void compact_family(prometheus::MetricFamily &family)
{
	auto first_element_to_remove =
		std::remove_if(family.metric.begin(), family.metric.end(),
			       [&family](auto metric) {
				       return is_metric_empty(family.type,
							      metric);
			       });
	// Keep at least one metric even if it's empty so it's easier to query
	if (first_element_to_remove == family.metric.begin())
		first_element_to_remove++;
	family.metric.erase(first_element_to_remove, family.metric.end());
}

static inline HistogramInt::BucketBoundaries getBoundries()
{
	return { 2,	 4,	  8,	   16,	    32,	     64,
		 128,	 256,	  512,	   1024,    2048,    4096,
		 8192,	 16384,	  32768,   65536,   131072,  262144,
		 524288, 1048576, 2097152, 4194304, 8388608, 16777216 };
}

PrometheusExposer::PrometheusExposer(prometheus::Registry &registry)
	: registry_(registry)
	, scrapingLatencies_(
		  prometheus::Builder<HistogramInt>()
			  .Name("monitoring__scraping_latencies")
			  .Help("Time duration of entire registry scraping [ms].")
			  .Register(registry))
	, successLatencies_(scrapingLatencies_.Add({ { kStatus, kSuccess } },
						   getBoundries()))
	, failureLatencies_(scrapingLatencies_.Add({ { kStatus, kFailure } },
						   getBoundries()))
{
}

PrometheusExposer::~PrometheusExposer()
{
	stop();
}

void PrometheusExposer::start(const sockaddr_t *addr, uint16_t port)
{
	const std::lock_guard<std::mutex> lock(mutex_);
	if (running_)
		PEXIT("Already running");

	if (addr->ss_family == AF_INET6)
		server_fd_ = socket(AF_INET6, SOCK_STREAM, 0);
	else if (addr->ss_family == AF_INET)
		server_fd_ = socket(AF_INET, SOCK_STREAM, 0);
	else
		PFATAL("Unsupported address family");

	if (server_fd_ == -1)
		PFATAL("Failed to create socket");

	const int opt = 1;
	if (setsockopt(server_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)))
		PEXIT("Failed to set socket options");

	if (addr->ss_family == AF_INET6) {
		struct sockaddr_in6 addr6;
		addr6.sin6_family = AF_INET6;
		addr6.sin6_addr = ((struct sockaddr_in6 *)addr)->sin6_addr;
		addr6.sin6_port = htons(port);
		if (bind(server_fd_, (struct sockaddr *)&addr6, sizeof(addr6)))
			PEXIT("Failed to bind socket, IPv6");
	} else {
		struct sockaddr_in addr4;
		addr4.sin_family = AF_INET;
		addr4.sin_addr = ((struct sockaddr_in *)addr)->sin_addr;
		addr4.sin_port = htons(port);
		if (bind(server_fd_, (struct sockaddr *)&addr4, sizeof(addr4)))
			PEXIT("Failed to bind socket, IPv4");
	}
	if (listen(server_fd_, 3))
		PEXIT("Failed to listen on socket");

	running_ = true;
	thread_id_ = std::thread{ server_thread, this };
}

void PrometheusExposer::stop()
{
	const std::lock_guard<std::mutex> lock(mutex_);

	if (running_) {
		running_ = false;
		shutdown(server_fd_, SHUT_RDWR); // Wakes up the thread
		thread_id_.join();
		close(server_fd_);
		server_fd_ = INVALID_FD;
	}
}

static inline uint64_t now_mono_ns(void)
{
	struct timespec ts;
	const int rc = clock_gettime(CLOCK_MONOTONIC, &ts);
	if (rc == 0) {
		return (uint64_t)ts.tv_sec * 1000000000ULL +
		       (uint64_t)ts.tv_nsec;
	} else {
		PERROR("Could not get the time");
		return 0;
	}
}

static inline int64_t get_elapsed_ms(uint64_t start_time_ns)
{
	return (now_mono_ns() - start_time_ns) / 1000000LL;
}

void *PrometheusExposer::server_thread(void *arg)
{
	PrometheusExposer *const exposer =
		static_cast<PrometheusExposer *>(arg);
	const auto labels =
		read_monitoring_labels(nfs_param.core_param.monitoring_labels);
	char buffer[1024];
	struct timeval current_time;
	uint64_t elapsed_seconds;

	while (exposer->running_) {
		const int client_fd = TEMP_FAILURE_RETRY(
			accept4(exposer->server_fd_, NULL, NULL, SOCK_CLOEXEC));
		if (client_fd < 0) {
			if (exposer->running_)
				PERROR("Failed to accept connection");
			continue;
		}
		const uint64_t start_time = now_mono_ns();
		recv(client_fd, buffer, sizeof(buffer), 0);

		MetricFamilies families = exposer->registry_.Collect();
#ifndef LEGACY_METRICS
		families = rename_metric_names(std::move(families));
#endif
		for (auto &family : families) {
			compact_family(family);
			add_monitoring_labels(family, labels);
		}

		SocketStreambuf<> socket_streambuf(client_fd);
		std::ostream socket_ostream(&socket_streambuf);
		socket_ostream << "HTTP/1.1 200 OK\r\n";
		socket_ostream
			<< "Content-Type: text/plain; version=0.0.4; charset=utf-8\r\n";
		socket_ostream << "\r\n";
		prometheus::TextSerializer::Serialize(socket_ostream, families);
		socket_ostream.flush();

		socket_streambuf.safe_close(client_fd);

		const int64_t elapsed_ms = get_elapsed_ms(start_time);
		if (socket_streambuf.was_aborted())
			exposer->failureLatencies_.Observe(elapsed_ms);
		else
			exposer->successLatencies_.Observe(elapsed_ms);

#ifdef HAVE_PROCPS
		if (nfs_param.core_param.enable_dynamic_metrics)
			update_mem_info();
#endif
		if (nfs_param.core_param.enable_dynamic_metrics)
			update_export_mem();
		gettimeofday(&current_time, nullptr);
		elapsed_seconds =
			(current_time.tv_sec - nfs_ServerBootTime.tv_sec);

		monitoring__gauge_set(ganesha_uptime_info, elapsed_seconds);
	}
	return NULL;
}

extern "C" {

void prometheus_exposer__start(const sockaddr_t *addr, uint16_t port,
			       prometheus_registry_handle_t registry_handle)
{
	static bool initialized = false;
	if (initialized)
		return;
	prometheus::Registry *registry_ptr =
		static_cast<prometheus::Registry *>(registry_handle.registry);
	static PrometheusExposer exposer(*registry_ptr);
	exposer.start(addr, port);
	initialized = true;
}

void prometheus_exposer__stop(prometheus_registry_handle_t registry_handle)
{
	static bool stopped = false;

	if (stopped)
		return;
	prometheus::Registry *registry_ptr =
		static_cast<prometheus::Registry *>(registry_handle.registry);
	static PrometheusExposer exposer(*registry_ptr);
	exposer.stop();
	stopped = true;
}

#ifdef HAVE_PROCPS
void update_mem_info()
{
	pid_t ganesha_pid;
	ganesha_pid = getpid();
	pid_t pids[] = { ganesha_pid, 0 };
	PROCTAB *proc = openproc(PROC_FILLMEM | PROC_FILLSTATUS |
					 PROC_FILLSTAT | PROC_PID,
				 pids);
	proc_t proc_info;
	memset(&proc_info, 0, sizeof(proc_info));

	if (readproc(proc, &proc_info) != NULL)
		dynamic_metrics__mem_info(proc_info);
}
#endif

static bool update_export(struct gsh_export *gsh_export,
			  void *status __attribute__((unused)))
{
	if (gsh_export == NULL)
		return false;

	struct fsal_obj_handle *export_fsal_obj = gsh_export->exp_root_obj;
	struct fsal_export *exp = gsh_export->fsal_export;
	const char *path = gsh_export->cfg_pseudopath;

	if (path == NULL || path[0] == '\0' || strcmp(path, "/") == 0)
		return true;

	if (export_fsal_obj == NULL || exp == NULL ||
	    exp->exp_ops.get_fs_dynamic_info == NULL)
		return true;

	fsal_dynamicfsinfo_t dynamic_info;
	fsal_status_t fsal_status = { ERR_FSAL_NO_ERROR, 0 };

	/* Set up a minimal op context for the duration of the call
	 * then release it immediately after.
	 */
	struct req_op_context op_context;
	get_gsh_export_ref(gsh_export);
	init_op_context_simple(&op_context, gsh_export, exp);

	fsal_status = exp->exp_ops.get_fs_dynamic_info(exp, export_fsal_obj,
						       &dynamic_info);
	release_op_context();
	if (FSAL_IS_ERROR(fsal_status)) {
		LogFullDebug(COMPONENT_FSAL,
			     "unable to fetch fs info with failure %s",
			     fsal_err_txt(fsal_status));
		return false;
	}
	LogFullDebug(COMPONENT_FSAL,
		     "dynamic_metrics_export_info details :"
		     " dynamic_info.total_bytes %" PRIu64
		     " dynamic_info.avail_bytes %" PRIu64
		     " dynamic_info.total_files %" PRIu64
		     " dynamic_info.avail_files %" PRIu64,
		     dynamic_info.total_bytes, dynamic_info.avail_bytes,
		     dynamic_info.total_files, dynamic_info.avail_files);
	if (dynamic_info.total_files == (uint64_t)-1 ||
	    dynamic_info.avail_files == (uint64_t)-1) {
		LogFullDebug(COMPONENT_FSAL,
			     "export %s: FSAL reports unsupported inode stats"
			     " (total_files=%" PRIu64 " avail_files=%" PRIu64
			     "); inode metrics will be omitted",
			     path, dynamic_info.total_files,
			     dynamic_info.avail_files);
	}
	dynamic_metrics_export_info(path, dynamic_info.total_bytes,
				    dynamic_info.avail_bytes,
				    dynamic_info.total_files,
				    dynamic_info.avail_files);

	return true;
}

void update_export_mem()
{
	foreach_gsh_export(update_export, false, NULL)
		;
}

} /* extern "C" */

} /* namespace ganesha_monitoring */

#endif /* USE_MONITORING */
