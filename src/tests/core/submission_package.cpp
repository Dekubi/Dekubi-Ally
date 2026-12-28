// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <memory>
#include <string_view>
#include <vector>
#include <catch2/catch_test_macros.hpp>

#include "core/file_sys/submission_package.h"
#include "core/file_sys/vfs/vfs_vector.h"
#include "core/loader/loader.h"

TEST_CASE("NSP automatic selection skips an unreadable application in a mixed package", "[nsp]") {
    using Loader::ResultStatus;
    std::map<u64, ResultStatus> programs{{0x2000, ResultStatus::ErrorBadNCAHeader},
                                         {0x2001, ResultStatus::Success},
                                         {0x2800, ResultStatus::Success}};
    CHECK(FileSys::DefaultNspProgram(programs, 0) == 0x2000);
    programs.emplace(0x4000, ResultStatus::Success);
    programs.emplace(0x6000, ResultStatus::Success);
    programs.emplace(0x6001, ResultStatus::Success);
    CHECK(FileSys::DefaultNspProgram(programs, 0) == 0x4000);
    CHECK(FileSys::DefaultNspProgram(programs, 1) == 0x6000);
    CHECK(FileSys::DefaultNspProgram({}, 0) == 0);
}

TEST_CASE("NSP discovery reports unreadable metadata without inventing a title", "[nsp]") {
    using Loader::ResultStatus;
    std::string_view name = "test.cnmt.nca";
    auto expected = ResultStatus::ErrorBadNCAHeader;
    SECTION("truncated metadata") {}
    SECTION("unrelated file") {
        name = "readme.txt";
        expected = ResultStatus::ErrorNSPMissingProgramNCA;
    }
    // PFS0 with one entry, a terminated name, and a one-byte payload.
    std::vector<u8> bytes(0x10 + 0x18 + name.size() + 2);
    std::copy_n("PFS0", 4, bytes.begin());
    bytes[4] = 1;
    bytes[8] = static_cast<u8>(name.size() + 1);
    bytes[0x18] = 1;
    std::copy(name.begin(), name.end(), bytes.begin() + 0x28);
    const FileSys::NSP package{
        std::make_shared<FileSys::VectorVfsFile>(std::move(bytes), "test.nsp")};
    REQUIRE(package.GetStatus() == ResultStatus::Success);
    CHECK(package.GetProgramStatus() == expected);
    CHECK(package.GetProgramTitleIDs().empty());
    CHECK(package.GetProgramTitleID() == 0);
}
