// SPDX-License-Identifier: LGPL-3.0-or-later

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>

#include "gtest.hh"

namespace
{

constexpr char test_dir[] = "odirect";
constexpr char test_filename[] = "data";
constexpr unsigned char sentinel = 0xff;
pthread_mutex_t io_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t io_cond = PTHREAD_COND_INITIALIZER;

struct IoResult {
	fsal_status_t status;
	size_t bytes;
};

class ODirectTest : public gtest::GaneshaFSALBaseTest {
    protected:
	void SetUp() override
	{
		attrs = {};
		ASSERT_NO_FATAL_FAILURE(GaneshaFSALBaseTest::SetUp());

		struct fsal_attrlist attrs_out;
		fsal_prepare_attrs(&attrs_out, 0);
		auto status = fsal_create(test_root, test_filename,
					  REGULAR_FILE, &attrs, nullptr, &file,
					  &attrs_out, nullptr, nullptr);
		fsal_release_attrs(&attrs_out);
		ASSERT_EQ(status.major, ERR_FSAL_NO_ERROR);
		ASSERT_NE(file, nullptr);

#ifdef STATX_DIOALIGN
		const std::string path = std::string(CTX_FULLPATH(op_ctx)) +
					 "/" + test_dir + "/" + test_filename;
		struct statx alignment = {};
		ASSERT_EQ(statx(AT_FDCWD, path.c_str(), 0, STATX_DIOALIGN,
				&alignment),
			  0)
			<< std::strerror(errno);
		if (!(alignment.stx_mask & STATX_DIOALIGN) ||
		    alignment.stx_dio_mem_align <= 1 ||
		    alignment.stx_dio_offset_align <= 1)
			GTEST_SKIP()
				<< "The export must report direct I/O alignment";

		length = size_t{ 8 } * alignment.stx_dio_offset_align;
		const size_t alignment_bytes =
			std::max<size_t>(alignment.stx_dio_mem_align,
					 sizeof(void *));
		ASSERT_EQ(posix_memalign(&write_buffer, alignment_bytes,
					 length + 2),
			  0);
		ASSERT_EQ(posix_memalign(&read_buffer, alignment_bytes,
					 length + 2),
			  0);
#else
		GTEST_SKIP() << "STATX_DIOALIGN is unavailable";
#endif
	}

	void TearDown() override
	{
		std::free(write_buffer);
		std::free(read_buffer);
		if (file) {
			EXPECT_EQ(fsal_remove(test_root, test_filename, nullptr,
					      nullptr)
					  .major,
				  ERR_FSAL_NO_ERROR);
			file->obj_ops->put_ref(file);
		}
		if (test_root)
			GaneshaFSALBaseTest::TearDown();
	}

	IoResult run_io(decltype(&fsal_read) op, void *buffer, uint64_t offset)
	{
		struct iovec iov = { buffer, length };
		struct fsal_io_arg arg = {};
		arg.iov = &iov;
		arg.iov_count = 1;
		arg.offset = offset;
		arg.io_request = length;

		struct async_process_data data = {};
		data.fsa_mutex = &io_mutex;
		data.fsa_cond = &io_cond;
		op(file, true, &arg, &data);
		return { data.ret, arg.io_amount };
	}

	void check_round_trip(size_t write_shift, size_t read_shift)
	{
		auto *source = static_cast<unsigned char *>(write_buffer) +
			       write_shift;
		auto *destination =
			static_cast<unsigned char *>(read_buffer) + read_shift;
		std::vector<unsigned char> payload(length);
		for (size_t i = 0; i < length; ++i)
			payload[i] = i % 251;
		std::memcpy(source, payload.data(), length);
		std::memset(read_buffer, sentinel, length + 2);

		auto written = run_io(fsal_write, source, 0);
		ASSERT_EQ(written.status.major, ERR_FSAL_NO_ERROR);
		ASSERT_EQ(written.bytes, length);

		auto read = run_io(fsal_read, destination, 0);
		ASSERT_EQ(read.status.major, ERR_FSAL_NO_ERROR);
		ASSERT_EQ(read.bytes, length);
		EXPECT_EQ(std::memcmp(destination, payload.data(), length), 0);
		EXPECT_EQ(destination[length], sentinel);
		if (read_shift) {
			EXPECT_EQ(destination[-1], sentinel);
		}
	}

	void *write_buffer = nullptr;
	void *read_buffer = nullptr;
	size_t length = 0;
	struct fsal_obj_handle *file = nullptr;
};

TEST_F(ODirectTest, AlignedBuffers)
{
	check_round_trip(0, 0);
}

TEST_F(ODirectTest, UnalignedWriteBuffer)
{
	check_round_trip(1, 0);
}

TEST_F(ODirectTest, UnalignedReadBuffer)
{
	check_round_trip(0, 1);
}

TEST_F(ODirectTest, RejectsUnalignedFileOffset)
{
	std::memset(write_buffer, 0, length);
	auto written = run_io(fsal_write, write_buffer, 1);
	EXPECT_EQ(written.status.major, ERR_FSAL_INVAL);
	EXPECT_EQ(written.status.minor, EINVAL);
	EXPECT_EQ(written.bytes, 0u);
}

} // namespace

int main(int argc, char **argv)
{
	::testing::InitGoogleTest(&argc, argv);
	if (argc != 2) {
		std::fprintf(stderr,
			     "Usage: %s <ganesha.conf with VFS ODirect=true "
			     "and export 77> [Google Test options]\n",
			     argv[0]);
		return EXIT_FAILURE;
	}

	gtest::env =
		new gtest::Environment(argv[1], nullptr, -1, nullptr, test_dir);
	::testing::AddGlobalTestEnvironment(gtest::env);
	return RUN_ALL_TESTS();
}
