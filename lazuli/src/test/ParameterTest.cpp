#include"ParameterTest.hpp"

namespace lazuli {

    TEST(ParameterTest, FileSpecifierCrawlerTest) {
        FileSpecifierSet fileSpecSet{
            "Test File Specifier",
            "test-file-spec",
            "A test file specifier for unit testing.",
            { "*.txt", "*.md" },
            nullptr
        };

        //1. every file should be inspected
        //2. every folder should be inspected
        //3. the contents of every folder should be inspected, recursively
        //4. specifiers such as folder/*.tif should be handled as if they were non-recursive folder inspections with an extension filter
        //5. openers can be expected to throw an error when fed unsupported files or folders, this should be sinlently caught and ignored

        //these will each be added in three ways: once as a direct file specifier, once as part of a folder specifier, and once as part of a wildcard specifier
        std::vector<Alignment> expectedAligns = {Alignment(0,0,1,1,10,10,"EPSG:26910"),
                                                 Alignment(10,10,11,11,10,10,"EPSG:26910"),
                                                 Alignment(20,20,21,21,10,10,"EPSG:26910"),
                                                 Alignment(30,30,31,31,10,10,"EPSG:26910") };

        MockDemOpener opener;
        TestFileSystemNoIO fileSystem;
        namespace fs = std::filesystem;
        fs::path baseDir = "C:/testdata";
        fileSystem.addDirectory(baseDir);
        for (const Alignment& align : expectedAligns) {
            fs::path filePath = baseDir / MockDemOpener::fileNameFromAlignment(align);
            fileSystem.addFile(filePath);
            fileSpecSet.addSpecifier(filePath.string());
        }
        fileSpecSet.addSpecifier(baseDir.string());
        fileSpecSet.addSpecifier((baseDir.string() + "/*.tif"));

        //because the ESRI grid format means that rasters are sometimes folders, we want to make sure the crawler passes folder into the opener, instead of merely checking their contents
        Alignment folderAlign(40, 40, 41, 41, 10, 10, "EPSG:26910");
        fileSystem.addDirectory(baseDir / MockDemOpener::fileNameFromAlignment(folderAlign));
        fileSpecSet.addSpecifier((baseDir.string() + "/" + MockDemOpener::fileNameFromAlignment(folderAlign)));

        std::vector<DemParameter::DemFileAlignment> foundAligns = fileSpecSet.getFiles<MockDemOpener, DemParameter::DemFileAlignment>(opener, dynamic_cast<FileSystemWrapper*>(&fileSystem));

        //each element of extectedAligns should appear exactly three times in foundAligns
        //folderAlign should appear exactly once
        for (const Alignment& align : expectedAligns) {
            size_t count = 0;
            for (const DemParameter::DemFileAlignment& found : foundAligns) {
                if (found.align == align) {
                    count++;
                }
            }
            EXPECT_EQ(count, 3) << "Alignment " << MockDemOpener::fileNameFromAlignment(align) << " found " << count << " times instead of 3.";
        }
        size_t folderCount = 0;
        for (const DemParameter::DemFileAlignment& found : foundAligns) {
            if (found.align == folderAlign) {
                folderCount++;
            }
        }
        EXPECT_EQ(folderCount, 1) << "Folder alignment found " << folderCount << " times instead of 1.";
    }

#ifdef _MSC_VER
    // Regression guard for the SEH-safe scan (fix/las-scan-seh-safe).
    // getFiles() runs the opener on every candidate across a thread pool; on a
    // network share a corrupt/transiently-unreadable header makes the native
    // LAS/GDAL reader raise a hard structured exception (access violation
    // 0xC0000005). Under /EHsc that SEH is NOT caught by a plain catch(...), so
    // before the fix a single bad file crashed the whole process. This test
    // injects an opener that raises an access violation on one file and asserts
    // the scan SURVIVES and skips only that file. If the __try/__except guard is
    // ever removed, this test crashes the test binary instead of passing.
    namespace {
        struct AvRaisingOpener {
            std::filesystem::path poison;
            std::string operator()(const std::filesystem::path& p) const {
                if (p == poison) {
                    volatile int* crash = nullptr; // deref null -> 0xC0000005
                    return std::to_string(*crash);
                }
                return p.string();
            }
        };
    }

    TEST(ParameterTest, FileSpecifierScanSurvivesAccessViolation) {
        FileSpecifierSet specSet{
            "Test File Specifier", "test-file-spec",
            "A test file specifier for unit testing.", { "*.laz" }, nullptr
        };
        namespace fs = std::filesystem;
        TestFileSystemNoIO fileSystem;
        fs::path baseDir = "C:/sehtestdata";
        fileSystem.addDirectory(baseDir);

        std::vector<fs::path> goodFiles;
        for (int i = 0; i < 5; ++i) {
            fs::path f = baseDir / ("file" + std::to_string(i) + ".laz");
            fileSystem.addFile(f);
            specSet.addSpecifier(f.string());
            if (i != 2) goodFiles.push_back(f);
        }
        fs::path poison = baseDir / "file2.laz";

        AvRaisingOpener opener{ poison };
        std::vector<std::string> found =
            specSet.getFiles<AvRaisingOpener, std::string>(
                opener, dynamic_cast<FileSystemWrapper*>(&fileSystem));

        // The poison file is skipped; the other four open normally. Reaching
        // this assertion at all proves the process survived the access violation.
        EXPECT_EQ(found.size(), 4u) << "expected 4 survivors after skipping the poison file";
        for (const fs::path& g : goodFiles) {
            bool present = false;
            for (const std::string& s : found) { if (s == g.string()) { present = true; break; } }
            EXPECT_TRUE(present) << "good file missing from scan results: " << g.string();
        }
        for (const std::string& s : found) {
            EXPECT_NE(s, poison.string()) << "poison file should have been skipped";
        }
    }
#endif // _MSC_VER
}