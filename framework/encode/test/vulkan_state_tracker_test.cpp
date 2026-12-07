/*
** Copyright (c) 2026 LunarG, Inc.
**
** Permission is hereby granted, free of charge, to any person obtaining a
** copy of this software and associated documentation files (the "Software"),
** to deal in the Software without restriction, including without limitation
** the rights to use, copy, modify, merge, publish, distribute, sublicense,
** and/or sell copies of the Software, and to permit persons to whom the
** Software is furnished to do so, subject to the following conditions:
**
** The above copyright notice and this permission notice shall be included in
** all copies or substantial portions of the Software.
**
** THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
** IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
** FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
** AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
** LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
** FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
** DEALINGS IN THE SOFTWARE.
*/

// Before any Vulkan header: on Linux, vulkan.h includes Xlib.h, whose macros break catch.hpp.
#include <catch2/catch.hpp>

#include "encode/vulkan_handle_wrapper_util.h"
#include "encode/vulkan_handle_wrappers.h"
#include "encode/vulkan_state_tracker.h"
#include "format/format.h"
#include "util/logging.h"

#include "vulkan/vulkan.h"

#include <array>
#include <deque>
#include <utility>
#include <vector>

namespace // Support functions and data for the VulkanStateTracker tests
{
gfxrecon::format::HandleId GetNextTrackedHandleId()
{
    static gfxrecon::format::HandleId next_id = 1000;
    return ++next_id;
}

// A dispatchable handle points to an object whose first member is the loader's dispatch table pointer.
struct DispatchableObject
{
    void* dispatch_table{ nullptr };
};

// The wrappers the state tracker reads, created as the capture layer creates them, for handles no driver has made.
class TrackedObjects
{
  public:
    TrackedObjects()
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        device_ = reinterpret_cast<VkDevice>(&device_object_);
        CreateWrappedHandle<PhysicalDeviceWrapper, NoParentWrapper, DeviceWrapper>(
            VK_NULL_HANDLE, NoParentWrapper::kHandleValue, &device_, GetNextTrackedHandleId);
    }

    ~TrackedObjects()
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        // Destroying a pool destroys the wrappers of its command buffers.
        for (VkCommandPool pool : command_pools_)
        {
            DestroyWrappedHandle<CommandPoolWrapper>(pool);
        }
        for (VkAccelerationStructureKHR acceleration_structure : acceleration_structures_)
        {
            DestroyWrappedHandle<AccelerationStructureKHRWrapper>(acceleration_structure);
        }
        for (VkBuffer buffer : buffers_)
        {
            DestroyWrappedHandle<BufferWrapper>(buffer);
        }
        for (VkImage image : images_)
        {
            DestroyWrappedHandle<ImageWrapper>(image);
        }
        DestroyWrappedHandle<DeviceWrapper>(device_);
    }

    VkCommandPool CreateCommandPool(uint32_t queue_family_index)
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkCommandPool pool = gfxrecon::format::FromHandleId<VkCommandPool>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, CommandPoolWrapper>(
            device_, NoParentWrapper::kHandleValue, &pool, GetNextTrackedHandleId);
        GetWrapper<CommandPoolWrapper>(pool)->queue_family_index = queue_family_index;

        command_pools_.push_back(pool);
        return pool;
    }

    VkCommandBuffer CreateCommandBuffer(VkCommandPool pool)
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkCommandBuffer command_buffer = reinterpret_cast<VkCommandBuffer>(&command_buffer_objects_.emplace_back());
        CreateWrappedHandle<DeviceWrapper, CommandPoolWrapper, CommandBufferWrapper>(
            device_, pool, &command_buffer, GetNextTrackedHandleId);

        return command_buffer;
    }

    VkBuffer CreateBuffer()
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkBuffer buffer = gfxrecon::format::FromHandleId<VkBuffer>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, BufferWrapper>(
            device_, NoParentWrapper::kHandleValue, &buffer, GetNextTrackedHandleId);

        buffers_.push_back(buffer);
        return buffer;
    }

    VkImage CreateImage()
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkImage image = gfxrecon::format::FromHandleId<VkImage>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, ImageWrapper>(
            device_, NoParentWrapper::kHandleValue, &image, GetNextTrackedHandleId);

        images_.push_back(image);
        return image;
    }

    VkAccelerationStructureKHR CreateAccelerationStructure()
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkAccelerationStructureKHR acceleration_structure =
            gfxrecon::format::FromHandleId<VkAccelerationStructureKHR>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, AccelerationStructureKHRWrapper>(
            device_, NoParentWrapper::kHandleValue, &acceleration_structure, GetNextTrackedHandleId);

        acceleration_structures_.push_back(acceleration_structure);
        return acceleration_structure;
    }

    VkDevice GetDevice() const { return device_; }

    gfxrecon::encode::vulkan_wrappers::DeviceWrapper* GetDeviceWrapper() const
    {
        return gfxrecon::encode::vulkan_wrappers::GetWrapper<gfxrecon::encode::vulkan_wrappers::DeviceWrapper>(device_);
    }

  private:
    uint64_t NextHandleValue() { return ++next_handle_value_; }

    uint64_t                       next_handle_value_{ 0x10000 };
    DispatchableObject             device_object_;
    VkDevice                       device_{ VK_NULL_HANDLE };
    std::deque<DispatchableObject> command_buffer_objects_; // A deque keeps the addresses the handles point to.
    std::vector<VkCommandPool>     command_pools_;
    std::vector<VkBuffer>          buffers_;
    std::vector<VkImage>           images_;

    std::vector<VkAccelerationStructureKHR> acceleration_structures_;
};

VkImageMemoryBarrier MakeLayoutTransition(VkImage image, VkImageLayout old_layout, VkImageLayout new_layout)
{
    VkImageMemoryBarrier barrier = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    barrier.oldLayout            = old_layout;
    barrier.newLayout            = new_layout;
    barrier.srcQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex  = VK_QUEUE_FAMILY_IGNORED;
    barrier.image                = image;
    barrier.subresourceRange     = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    return barrier;
}

constexpr VkDeviceSize       kBufferSize          = 0x1000;
constexpr VkDeviceAddress    kAccelerationAddress = 0x40000;
constexpr VkBufferUsageFlags kInputUsage        = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
constexpr VkBufferUsageFlags kAccelerationUsage = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;

// Keeps logging initialized for as long as the objects declared after it are alive.
struct LogScope
{
    LogScope() { gfxrecon::util::Log::Init(gfxrecon::util::LoggingSeverity::kError); }
    ~LogScope() { gfxrecon::util::Log::Release(); }
};

// One acceleration structure, the buffers its build reads, and the command buffer the build is recorded into.
struct AccelerationStructureBuildObjects
{
    LogScope                             log_scope;
    TrackedObjects                       objects;
    gfxrecon::encode::VulkanStateTracker tracker;

    VkCommandBuffer            command_buffer{ objects.CreateCommandBuffer(objects.CreateCommandPool(0)) };
    VkAccelerationStructureKHR acceleration_structure{ VK_NULL_HANDLE };

    // Creates a buffer and registers its device address with the state tracker.
    VkBuffer AddBuffer(VkDeviceAddress address, VkBufferUsageFlags usage)
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        const VkBuffer buffer = objects.CreateBuffer();

        auto* wrapper   = GetWrapper<BufferWrapper>(buffer);
        wrapper->device = objects.GetDeviceWrapper();
        wrapper->size   = kBufferSize;
        wrapper->usage  = usage;
        tracker.TrackBufferDeviceAddress(objects.GetDevice(), buffer, address);

        return buffer;
    }

    // Creates the acceleration structure and places it at the start of a backing buffer.
    gfxrecon::encode::vulkan_wrappers::AccelerationStructureKHRWrapper*
    AddAccelerationStructure(VkAccelerationStructureTypeKHR type, VkBuffer backing_buffer)
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        acceleration_structure = objects.CreateAccelerationStructure();

        auto* wrapper    = GetWrapper<AccelerationStructureKHRWrapper>(acceleration_structure);
        wrapper->device  = objects.GetDeviceWrapper();
        wrapper->type    = type;
        wrapper->buffer  = GetWrapper<BufferWrapper>(backing_buffer);
        wrapper->offset  = 0;
        wrapper->size    = kBufferSize;
        wrapper->address = kAccelerationAddress;
        return wrapper;
    }

    const gfxrecon::encode::AccelerationStructureKHRBuildCommandData& LatestBuildCommand(VkBuffer backing_buffer) const
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        auto* wrapper = GetWrapper<BufferWrapper>(backing_buffer);
        REQUIRE(wrapper->acceleration_structures.count(kAccelerationAddress) == 1);
        const auto& build_state = wrapper->acceleration_structures.at(kAccelerationAddress);
        REQUIRE(build_state.latest_build_command.has_value());
        return *build_state.latest_build_command;
    }

    const std::vector<std::pair<gfxrecon::encode::vulkan_wrappers::AccelerationStructureKHRWrapper*,
                                gfxrecon::encode::vulkan_wrappers::CommandBufferWrapper::tlas_build_info>>&
    TlasBuildInfos() const
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        return GetWrapper<CommandBufferWrapper>(command_buffer)->tlas_build_info_map;
    }
};

VkAccelerationStructureBuildGeometryInfoKHR MakeBuildInfo(VkAccelerationStructureTypeKHR type,
                                                          VkAccelerationStructureKHR     acceleration_structure,
                                                          uint32_t                       geometry_count)
{
    VkAccelerationStructureBuildGeometryInfoKHR build_info{};
    build_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    build_info.type  = type;
    // Updates must be recorded as full builds with no source; the tracker is expected to rewrite these.
    build_info.mode                     = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
    build_info.srcAccelerationStructure = acceleration_structure;
    build_info.dstAccelerationStructure = acceleration_structure;
    build_info.geometryCount            = geometry_count;
    return build_info;
}

VkAccelerationStructureGeometryKHR MakeTrianglesGeometry(VkDeviceAddress vertex_address, VkDeviceAddress index_address)
{
    VkAccelerationStructureGeometryKHR geometry{};
    geometry.sType                           = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geometry.geometryType                    = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geometry.geometry.triangles.sType        = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    geometry.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    geometry.geometry.triangles.vertexData.deviceAddress = vertex_address;
    geometry.geometry.triangles.vertexStride             = 12;
    geometry.geometry.triangles.maxVertex                = 2;
    geometry.geometry.triangles.indexType                = VK_INDEX_TYPE_UINT32;
    geometry.geometry.triangles.indexData.deviceAddress  = index_address;
    return geometry;
}

VkAccelerationStructureGeometryKHR MakeAabbsGeometry(VkDeviceAddress aabb_address)
{
    VkAccelerationStructureGeometryKHR geometry{};
    geometry.sType                             = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geometry.geometryType                      = VK_GEOMETRY_TYPE_AABBS_KHR;
    geometry.geometry.aabbs.sType              = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR;
    geometry.geometry.aabbs.data.deviceAddress = aabb_address;
    geometry.geometry.aabbs.stride             = sizeof(VkAabbPositionsKHR);
    return geometry;
}

VkAccelerationStructureGeometryKHR MakeInstancesGeometry(VkDeviceAddress instance_address, VkBool32 array_of_pointers)
{
    VkAccelerationStructureGeometryKHR geometry{};
    geometry.sType                              = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geometry.geometryType                       = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geometry.geometry.instances.sType           = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    geometry.geometry.instances.arrayOfPointers = array_of_pointers;
    geometry.geometry.instances.data.deviceAddress = instance_address;
    return geometry;
}

void CheckRangeEqual(const VkAccelerationStructureBuildRangeInfoKHR& actual,
                     const VkAccelerationStructureBuildRangeInfoKHR& expected)
{
    CHECK(actual.primitiveCount == expected.primitiveCount);
    CHECK(actual.primitiveOffset == expected.primitiveOffset);
    CHECK(actual.firstVertex == expected.firstVertex);
    CHECK(actual.transformOffset == expected.transformOffset);
}

void CheckInputBuffer(const gfxrecon::encode::AccelerationStructureKHRBuildCommandData& command,
                      VkBuffer                                                          buffer,
                      VkDeviceAddress                                                   address)
{
    using namespace gfxrecon::encode::vulkan_wrappers;

    const gfxrecon::format::HandleId handle_id = GetWrappedId<BufferWrapper>(buffer);
    REQUIRE(command.input_buffers.count(handle_id) == 1);

    const auto& input = command.input_buffers.at(handle_id);
    CHECK(input.handle == buffer);
    CHECK(input.handle_id == handle_id);
    CHECK(input.capture_address == address);
    CHECK(input.created_size == kBufferSize);
}
} // namespace

TEST_CASE("Every submit in a batch applies its command buffers' image layouts", "[state_tracking]")
{
    using gfxrecon::encode::vulkan_wrappers::GetWrapper;
    using gfxrecon::encode::vulkan_wrappers::ImageWrapper;

    gfxrecon::util::Log::Init(gfxrecon::util::LoggingSeverity::kError);

    {
        TrackedObjects                       objects;
        gfxrecon::encode::VulkanStateTracker tracker;

        const VkCommandPool   pool           = objects.CreateCommandPool(0);
        const VkCommandBuffer command_buffer = objects.CreateCommandBuffer(pool);
        const VkImage         image          = objects.CreateImage();

        const VkImageMemoryBarrier barrier =
            MakeLayoutTransition(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        tracker.TrackImageBarriers(command_buffer, 1, &barrier);

        REQUIRE(GetWrapper<ImageWrapper>(image)->current_layout == VK_IMAGE_LAYOUT_UNDEFINED);

        // The first submit carries no command buffers, as a submit that only waits on or signals semaphores does.
        SECTION("vkQueueSubmit")
        {
            VkSubmitInfo submits[2]       = { { VK_STRUCTURE_TYPE_SUBMIT_INFO }, { VK_STRUCTURE_TYPE_SUBMIT_INFO } };
            submits[1].commandBufferCount = 1;
            submits[1].pCommandBuffers    = &command_buffer;

            tracker.TrackCommandBufferSubmissions(2, submits);

            REQUIRE(GetWrapper<ImageWrapper>(image)->current_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }

        SECTION("vkQueueSubmit2")
        {
            VkCommandBufferSubmitInfo command_buffer_info = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
            command_buffer_info.commandBuffer             = command_buffer;

            VkSubmitInfo2 submits[2] = { { VK_STRUCTURE_TYPE_SUBMIT_INFO_2 }, { VK_STRUCTURE_TYPE_SUBMIT_INFO_2 } };
            submits[1].commandBufferInfoCount = 1;
            submits[1].pCommandBufferInfos    = &command_buffer_info;

            tracker.TrackCommandBufferSubmissions2(2, submits);

            REQUIRE(GetWrapper<ImageWrapper>(image)->current_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
    }

    gfxrecon::util::Log::Release();
}

TEST_CASE("TrackAccelerationStructureBuildCommand deep-copies geometries passed through pGeometries",
          "[state_tracking][acceleration_structure]")
{
    constexpr VkDeviceAddress kVertexAddress = 0x10000;
    constexpr VkDeviceAddress kIndexAddress  = 0x20000;
    constexpr VkDeviceAddress kAabbAddress   = 0x30000;

    AccelerationStructureBuildObjects fake;

    const VkBuffer vertex_buffer = fake.AddBuffer(kVertexAddress, kInputUsage);
    const VkBuffer index_buffer  = fake.AddBuffer(kIndexAddress, kInputUsage);
    const VkBuffer aabb_buffer   = fake.AddBuffer(kAabbAddress, kInputUsage);
    const VkBuffer blas_buffer   = fake.AddBuffer(kAccelerationAddress, kAccelerationUsage);
    fake.AddAccelerationStructure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, blas_buffer);

    // pGeometries: a contiguous array of geometries. The index address points into the middle of its buffer.
    std::array<VkAccelerationStructureGeometryKHR, 2> geometries = {
        MakeTrianglesGeometry(kVertexAddress, kIndexAddress + 0x100), MakeAabbsGeometry(kAabbAddress)
    };
    std::array<VkAccelerationStructureBuildRangeInfoKHR, 2> ranges       = { { { 1, 0, 0, 0 }, { 4, 0x80, 0, 0 } } };
    const VkAccelerationStructureBuildRangeInfoKHR*         range_ptrs[] = { ranges.data() };

    VkAccelerationStructureBuildGeometryInfoKHR build_info =
        MakeBuildInfo(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, fake.acceleration_structure, 2);
    build_info.pGeometries = geometries.data();

    fake.tracker.TrackAccelerationStructureBuildCommand(fake.command_buffer, 1, &build_info, range_ptrs);

    // The application may release its arrays as soon as the command is recorded. Wipe them to prove the tracker
    // keeps its own copy.
    const auto expected_geometries = geometries;
    const auto expected_ranges     = ranges;
    geometries.fill({});
    ranges.fill({});
    build_info = {};

    const auto& command = fake.LatestBuildCommand(blas_buffer);

    SECTION("build info is recorded as a full build of the destination")
    {
        CHECK(command.type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
        CHECK(command.buffer == blas_buffer);
        CHECK(command.size == kBufferSize);
        CHECK(command.offset == 0);
        CHECK(command.geometry_info.mode == VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR);
        CHECK(command.geometry_info.srcAccelerationStructure == VK_NULL_HANDLE);
        CHECK(command.geometry_info.dstAccelerationStructure == fake.acceleration_structure);
        CHECK(command.geometry_info.geometryCount == expected_geometries.size());
    }

    SECTION("geometries are copied into tracker-owned memory")
    {
        REQUIRE(command.geometry_info.pGeometries != nullptr);
        CHECK(command.geometry_info.ppGeometries == nullptr);
        CHECK(command.geometry_info.pGeometries != geometries.data());
        CHECK(command.geometry_info_memory != nullptr);

        const auto& triangles = command.geometry_info.pGeometries[0];
        CHECK(triangles.geometryType == VK_GEOMETRY_TYPE_TRIANGLES_KHR);
        CHECK(triangles.geometry.triangles.vertexData.deviceAddress == kVertexAddress);
        CHECK(triangles.geometry.triangles.indexData.deviceAddress == kIndexAddress + 0x100);
        CHECK(triangles.geometry.triangles.vertexFormat == VK_FORMAT_R32G32B32_SFLOAT);
        CHECK(triangles.geometry.triangles.maxVertex == 2);

        const auto& aabbs = command.geometry_info.pGeometries[1];
        CHECK(aabbs.geometryType == VK_GEOMETRY_TYPE_AABBS_KHR);
        CHECK(aabbs.geometry.aabbs.data.deviceAddress == kAabbAddress);
        CHECK(aabbs.geometry.aabbs.stride == sizeof(VkAabbPositionsKHR));
    }

    SECTION("exactly one range info is stored per geometry")
    {
        REQUIRE(command.build_range_infos.size() == expected_ranges.size());
        CheckRangeEqual(command.build_range_infos[0], expected_ranges[0]);
        CheckRangeEqual(command.build_range_infos[1], expected_ranges[1]);
    }

    SECTION("every referenced input buffer is resolved from its device address")
    {
        REQUIRE(command.input_buffers.size() == 3);
        CheckInputBuffer(command, vertex_buffer, kVertexAddress);
        CheckInputBuffer(command, index_buffer, kIndexAddress);
        CheckInputBuffer(command, aabb_buffer, kAabbAddress);
    }

    SECTION("a bottom-level build records no TLAS instance information")
    {
        CHECK(fake.TlasBuildInfos().empty());
    }
}

TEST_CASE("TrackAccelerationStructureBuildCommand deep-copies geometries passed through ppGeometries",
          "[state_tracking][acceleration_structure]")
{
    constexpr VkDeviceAddress kInstanceAddress0 = 0x10000;
    constexpr VkDeviceAddress kInstanceAddress1 = 0x20000;

    AccelerationStructureBuildObjects fake;

    const VkBuffer instance_buffer0 = fake.AddBuffer(kInstanceAddress0, kInputUsage);
    const VkBuffer instance_buffer1 = fake.AddBuffer(kInstanceAddress1, kInputUsage);
    const VkBuffer tlas_buffer      = fake.AddBuffer(kAccelerationAddress, kAccelerationUsage);
    auto* as_wrapper = fake.AddAccelerationStructure(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, tlas_buffer);

    // ppGeometries: geometries live in separate allocations referenced through an array of pointers.
    VkAccelerationStructureGeometryKHR        geometry0       = MakeInstancesGeometry(kInstanceAddress0, VK_FALSE);
    VkAccelerationStructureGeometryKHR        geometry1       = MakeInstancesGeometry(kInstanceAddress1, VK_TRUE);
    const VkAccelerationStructureGeometryKHR* geometry_ptrs[] = { &geometry0, &geometry1 };

    // Distinct per-geometry ranges, so the TLAS bookkeeping must read ranges[g] rather than ranges[0].
    std::array<VkAccelerationStructureBuildRangeInfoKHR, 2> ranges       = { { { 3, 0, 0, 0 }, { 5, 64, 0, 0 } } };
    const VkAccelerationStructureBuildRangeInfoKHR*         range_ptrs[] = { ranges.data() };

    VkAccelerationStructureBuildGeometryInfoKHR build_info =
        MakeBuildInfo(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, fake.acceleration_structure, 2);
    build_info.ppGeometries = geometry_ptrs;

    fake.tracker.TrackAccelerationStructureBuildCommand(fake.command_buffer, 1, &build_info, range_ptrs);

    const auto expected_ranges = ranges;
    geometry0                  = {};
    geometry1                  = {};
    geometry_ptrs[0]           = nullptr;
    geometry_ptrs[1]           = nullptr;
    ranges.fill({});
    build_info = {};

    const auto& command = fake.LatestBuildCommand(tlas_buffer);

    SECTION("build info is recorded as a full build of the destination")
    {
        CHECK(command.type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR);
        CHECK(command.buffer == tlas_buffer);
        CHECK(command.geometry_info.mode == VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR);
        CHECK(command.geometry_info.srcAccelerationStructure == VK_NULL_HANDLE);
        CHECK(command.geometry_info.geometryCount == 2);
    }

    SECTION("the pointer array and every pointee are copied into tracker-owned memory")
    {
        CHECK(command.geometry_info.pGeometries == nullptr);
        REQUIRE(command.geometry_info.ppGeometries != nullptr);
        CHECK(command.geometry_info.ppGeometries != geometry_ptrs);
        CHECK(command.geometry_info_memory != nullptr);

        REQUIRE(command.geometry_info.ppGeometries[0] != nullptr);
        REQUIRE(command.geometry_info.ppGeometries[1] != nullptr);
        CHECK(command.geometry_info.ppGeometries[0] != &geometry0);
        CHECK(command.geometry_info.ppGeometries[1] != &geometry1);

        const auto& instances0 = *command.geometry_info.ppGeometries[0];
        CHECK(instances0.geometryType == VK_GEOMETRY_TYPE_INSTANCES_KHR);
        CHECK(instances0.geometry.instances.data.deviceAddress == kInstanceAddress0);
        CHECK(instances0.geometry.instances.arrayOfPointers == VK_FALSE);

        const auto& instances1 = *command.geometry_info.ppGeometries[1];
        CHECK(instances1.geometryType == VK_GEOMETRY_TYPE_INSTANCES_KHR);
        CHECK(instances1.geometry.instances.data.deviceAddress == kInstanceAddress1);
        CHECK(instances1.geometry.instances.arrayOfPointers == VK_TRUE);
    }

    SECTION("exactly one range info is stored per geometry")
    {
        REQUIRE(command.build_range_infos.size() == expected_ranges.size());
        CheckRangeEqual(command.build_range_infos[0], expected_ranges[0]);
        CheckRangeEqual(command.build_range_infos[1], expected_ranges[1]);
    }

    SECTION("every referenced input buffer is resolved from its device address")
    {
        REQUIRE(command.input_buffers.size() == 2);
        CheckInputBuffer(command, instance_buffer0, kInstanceAddress0);
        CheckInputBuffer(command, instance_buffer1, kInstanceAddress1);
    }

    SECTION("TLAS instance information uses each geometry's own range info")
    {
        const auto& tlas_infos = fake.TlasBuildInfos();
        REQUIRE(tlas_infos.size() == 2);

        CHECK(tlas_infos[0].first == as_wrapper);
        CHECK(tlas_infos[0].second.address == kInstanceAddress0);
        CHECK(tlas_infos[0].second.blas_count == expected_ranges[0].primitiveCount);
        CHECK(tlas_infos[0].second.offset == expected_ranges[0].primitiveOffset);

        CHECK(tlas_infos[1].first == as_wrapper);
        CHECK(tlas_infos[1].second.address == kInstanceAddress1);
        CHECK(tlas_infos[1].second.blas_count == expected_ranges[1].primitiveCount);
        CHECK(tlas_infos[1].second.offset == expected_ranges[1].primitiveOffset);
    }
}

namespace
{
struct MutableDescriptorSetObjects
{
    LogScope                             log_scope;
    TrackedObjects                       objects;
    gfxrecon::encode::VulkanStateTracker tracker;

    VkDescriptorPool      descriptor_pool{ VK_NULL_HANDLE };
    VkDescriptorSetLayout descriptor_set_layout{ VK_NULL_HANDLE };
    VkDescriptorSet       descriptor_set{ VK_NULL_HANDLE };

    std::vector<VkBufferView> buffer_views;
    std::vector<VkImageView>  image_views;
    std::vector<VkSampler>    samplers;

    explicit MutableDescriptorSetObjects(uint32_t descriptor_count)
    {
        using namespace gfxrecon::encode;
        using namespace gfxrecon::encode::vulkan_wrappers;

        const VkDevice device = objects.GetDevice();

        descriptor_pool = gfxrecon::format::FromHandleId<VkDescriptorPool>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, DescriptorPoolWrapper>(
            device, NoParentWrapper::kHandleValue, &descriptor_pool, GetNextTrackedHandleId);

        descriptor_set_layout = gfxrecon::format::FromHandleId<VkDescriptorSetLayout>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, DescriptorSetLayoutWrapper>(
            device, NoParentWrapper::kHandleValue, &descriptor_set_layout, GetNextTrackedHandleId);

        descriptor_set = gfxrecon::format::FromHandleId<VkDescriptorSet>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, DescriptorPoolWrapper, DescriptorSetWrapper>(
            device, descriptor_pool, &descriptor_set, GetNextTrackedHandleId);

        auto* set_wrapper   = GetWrapper<DescriptorSetWrapper>(descriptor_set);
        set_wrapper->device = objects.GetDeviceWrapper();

        vulkan_state_info::DescriptorInfo info;
        info.type                       = VK_DESCRIPTOR_TYPE_MUTABLE_EXT;
        info.count                      = descriptor_count;
        info.written                    = std::make_unique<bool[]>(descriptor_count);
        info.handle_ids                 = std::make_unique<gfxrecon::format::HandleId[]>(descriptor_count);
        info.sampler_ids                = std::make_unique<gfxrecon::format::HandleId[]>(descriptor_count);
        info.images                     = std::make_unique<VkDescriptorImageInfo[]>(descriptor_count);
        info.storage_images             = std::make_unique<VkDescriptorImageInfo[]>(descriptor_count);
        info.buffers                    = std::make_unique<VkDescriptorBufferInfo[]>(descriptor_count);
        info.storage_buffers            = std::make_unique<VkDescriptorBufferInfo[]>(descriptor_count);
        info.uniform_texel_buffer_views = std::make_unique<VkBufferView[]>(descriptor_count);
        info.storage_texel_buffer_views = std::make_unique<VkBufferView[]>(descriptor_count);
        info.acceleration_structures    = std::make_unique<VkAccelerationStructureKHR[]>(descriptor_count);
        info.mutable_type               = std::make_unique<VkDescriptorType[]>(descriptor_count);
        std::fill(info.written.get(), info.written.get() + descriptor_count, false);
        std::fill(info.mutable_type.get(), info.mutable_type.get() + descriptor_count, VK_DESCRIPTOR_TYPE_MUTABLE_EXT);
        set_wrapper->bindings.emplace(0, std::move(info));
    }

    ~MutableDescriptorSetObjects()
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        for (VkSampler sampler : samplers)
        {
            DestroyWrappedHandle<SamplerWrapper>(sampler);
        }
        for (VkImageView view : image_views)
        {
            DestroyWrappedHandle<ImageViewWrapper>(view);
        }
        for (VkBufferView view : buffer_views)
        {
            DestroyWrappedHandle<BufferViewWrapper>(view);
        }
        DestroyWrappedHandle<DescriptorSetWrapper>(descriptor_set);
        DestroyWrappedHandle<DescriptorSetLayoutWrapper>(descriptor_set_layout);
        DestroyWrappedHandle<DescriptorPoolWrapper>(descriptor_pool);
    }

    VkBufferView CreateBufferView(VkBuffer buffer)
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkBufferView view = gfxrecon::format::FromHandleId<VkBufferView>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, BufferViewWrapper>(
            objects.GetDevice(), NoParentWrapper::kHandleValue, &view, GetNextTrackedHandleId);
        GetWrapper<BufferViewWrapper>(view)->buffer = GetWrapper<BufferWrapper>(buffer);
        buffer_views.push_back(view);
        return view;
    }

    VkImageView CreateImageView(VkImage image)
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkImageView view = gfxrecon::format::FromHandleId<VkImageView>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, ImageViewWrapper>(
            objects.GetDevice(), NoParentWrapper::kHandleValue, &view, GetNextTrackedHandleId);
        GetWrapper<ImageViewWrapper>(view)->image = GetWrapper<ImageWrapper>(image);
        image_views.push_back(view);
        return view;
    }

    VkSampler CreateSampler()
    {
        using namespace gfxrecon::encode::vulkan_wrappers;

        VkSampler sampler = gfxrecon::format::FromHandleId<VkSampler>(NextHandleValue());
        CreateWrappedHandle<DeviceWrapper, NoParentWrapper, SamplerWrapper>(
            objects.GetDevice(), NoParentWrapper::kHandleValue, &sampler, GetNextTrackedHandleId);
        samplers.push_back(sampler);
        return sampler;
    }

    const gfxrecon::encode::vulkan_state_info::DescriptorInfo& Binding0() const
    {
        using namespace gfxrecon::encode::vulkan_wrappers;
        return GetWrapper<DescriptorSetWrapper>(descriptor_set)->bindings.at(0);
    }

  private:
    uint64_t NextHandleValue() { return ++next_handle_value_; }
    uint64_t next_handle_value_{ 0x20000 };
};
} // namespace

TEST_CASE("TrackUpdateDescriptorSets stores mutable texel buffer views by write descriptorType",
          "[VulkanStateTracker][MutableDescriptor]")
{
    using namespace gfxrecon::encode::vulkan_wrappers;

    MutableDescriptorSetObjects fixture(2);
    const VkBuffer              uniform_buf  = fixture.objects.CreateBuffer();
    const VkBuffer              storage_buf  = fixture.objects.CreateBuffer();
    const VkBufferView          uniform_view = fixture.CreateBufferView(uniform_buf);
    const VkBufferView          storage_view = fixture.CreateBufferView(storage_buf);

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet           = fixture.descriptor_set;
    writes[0].dstBinding       = 0;
    writes[0].dstArrayElement  = 0;
    writes[0].descriptorCount  = 1;
    writes[0].descriptorType   = VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
    writes[0].pTexelBufferView = &uniform_view;

    writes[1].sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet           = fixture.descriptor_set;
    writes[1].dstBinding       = 0;
    writes[1].dstArrayElement  = 1;
    writes[1].descriptorCount  = 1;
    writes[1].descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
    writes[1].pTexelBufferView = &storage_view;

    fixture.tracker.TrackUpdateDescriptorSets(2, writes, 0, nullptr);

    const auto& binding = fixture.Binding0();
    CHECK(binding.written[0]);
    CHECK(binding.mutable_type[0] == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
    CHECK(binding.uniform_texel_buffer_views[0] == uniform_view);
    CHECK(binding.storage_texel_buffer_views[0] == VK_NULL_HANDLE);
    CHECK(binding.handle_ids[0] == GetWrappedId<BufferViewWrapper>(uniform_view));

    CHECK(binding.written[1]);
    CHECK(binding.mutable_type[1] == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
    CHECK(binding.storage_texel_buffer_views[1] == storage_view);
    CHECK(binding.uniform_texel_buffer_views[1] == VK_NULL_HANDLE);
    CHECK(binding.handle_ids[1] == GetWrappedId<BufferViewWrapper>(storage_view));
}

TEST_CASE("TrackUpdateDescriptorSetWithTemplate updates mutable descriptors using entry type",
          "[VulkanStateTracker][MutableDescriptor]")
{
    using namespace gfxrecon::encode;
    using namespace gfxrecon::encode::vulkan_wrappers;

    MutableDescriptorSetObjects      fixture(7);
    const VkImage                    sampled_img  = fixture.objects.CreateImage();
    const VkImage                    storage_img  = fixture.objects.CreateImage();
    const VkImageView                sampled_view = fixture.CreateImageView(sampled_img);
    const VkImageView                storage_view = fixture.CreateImageView(storage_img);
    const VkSampler                  sampler      = fixture.CreateSampler();
    const VkBuffer                   uniform_buf  = fixture.objects.CreateBuffer();
    const VkBuffer                   storage_buf  = fixture.objects.CreateBuffer();
    const VkBufferView               utex_view    = fixture.CreateBufferView(uniform_buf);
    const VkBufferView               stex_view    = fixture.CreateBufferView(storage_buf);
    const VkAccelerationStructureKHR accel        = fixture.objects.CreateAccelerationStructure();

    struct TemplateData
    {
        VkDescriptorImageInfo      combined_image;
        VkDescriptorImageInfo      storage_image;
        VkDescriptorBufferInfo     uniform_buffer;
        VkDescriptorBufferInfo     storage_buffer;
        VkBufferView               uniform_texel_view;
        VkBufferView               storage_texel_view;
        VkAccelerationStructureKHR accel_struct;
    };

    TemplateData data{};
    data.combined_image     = { sampler, sampled_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    data.storage_image      = { VK_NULL_HANDLE, storage_view, VK_IMAGE_LAYOUT_GENERAL };
    data.uniform_buffer     = { uniform_buf, 0, 256 };
    data.storage_buffer     = { storage_buf, 64, 512 };
    data.uniform_texel_view = utex_view;
    data.storage_texel_view = stex_view;
    data.accel_struct       = accel;

    UpdateTemplateInfo info{};
    info.image_info.push_back({ 0,
                                0,
                                1,
                                offsetof(TemplateData, combined_image),
                                sizeof(VkDescriptorImageInfo),
                                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER });
    info.image_info.push_back({ 0,
                                1,
                                1,
                                offsetof(TemplateData, storage_image),
                                sizeof(VkDescriptorImageInfo),
                                VK_DESCRIPTOR_TYPE_STORAGE_IMAGE });
    info.buffer_info.push_back({ 0,
                                 2,
                                 1,
                                 offsetof(TemplateData, uniform_buffer),
                                 sizeof(VkDescriptorBufferInfo),
                                 VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER });
    info.buffer_info.push_back({ 0,
                                 3,
                                 1,
                                 offsetof(TemplateData, storage_buffer),
                                 sizeof(VkDescriptorBufferInfo),
                                 VK_DESCRIPTOR_TYPE_STORAGE_BUFFER });
    info.texel_buffer_view.push_back({ 0,
                                       4,
                                       1,
                                       offsetof(TemplateData, uniform_texel_view),
                                       sizeof(VkBufferView),
                                       VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER });
    info.texel_buffer_view.push_back({ 0,
                                       5,
                                       1,
                                       offsetof(TemplateData, storage_texel_view),
                                       sizeof(VkBufferView),
                                       VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER });
    info.acceleration_structure_khr.push_back({ 0,
                                                6,
                                                1,
                                                offsetof(TemplateData, accel_struct),
                                                sizeof(VkAccelerationStructureKHR),
                                                VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR });

    fixture.tracker.TrackUpdateDescriptorSetWithTemplate(fixture.descriptor_set, &info, &data);

    const auto& binding = fixture.Binding0();
    CHECK(binding.mutable_type[0] == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
    CHECK(binding.images[0].imageView == sampled_view);
    CHECK(binding.images[0].sampler == sampler);
    CHECK(binding.sampler_ids[0] == GetWrappedId<SamplerWrapper>(sampler));
    CHECK(binding.handle_ids[0] == GetWrappedId<ImageViewWrapper>(sampled_view));

    CHECK(binding.mutable_type[1] == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
    CHECK(binding.storage_images[1].imageView == storage_view);
    CHECK(binding.handle_ids[1] == GetWrappedId<ImageViewWrapper>(storage_view));

    CHECK(binding.mutable_type[2] == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    CHECK(binding.buffers[2].buffer == uniform_buf);
    CHECK(binding.buffers[2].range == 256);

    CHECK(binding.mutable_type[3] == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    CHECK(binding.storage_buffers[3].buffer == storage_buf);
    CHECK(binding.storage_buffers[3].offset == 64);

    CHECK(binding.mutable_type[4] == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
    CHECK(binding.uniform_texel_buffer_views[4] == utex_view);
    CHECK(binding.storage_texel_buffer_views[4] == VK_NULL_HANDLE);

    CHECK(binding.mutable_type[5] == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
    CHECK(binding.storage_texel_buffer_views[5] == stex_view);
    CHECK(binding.uniform_texel_buffer_views[5] == VK_NULL_HANDLE);

    CHECK(binding.mutable_type[6] == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR);
    CHECK(binding.acceleration_structures[6] == accel);
    CHECK(binding.handle_ids[6] == GetWrappedId<AccelerationStructureKHRWrapper>(accel));
}

TEST_CASE("TrackPipelineDescriptors records modified assets from mutable storage descriptors",
          "[VulkanStateTracker][MutableDescriptor]")
{
    using namespace gfxrecon::encode::vulkan_wrappers;

    MutableDescriptorSetObjects fixture(7);
    const VkCommandPool         pool         = fixture.objects.CreateCommandPool(0);
    const VkCommandBuffer       cmd_buf      = fixture.objects.CreateCommandBuffer(pool);
    const VkImage               sampled_img  = fixture.objects.CreateImage();
    const VkImage               storage_img  = fixture.objects.CreateImage();
    const VkImageView           sampled_view = fixture.CreateImageView(sampled_img);
    const VkImageView           storage_view = fixture.CreateImageView(storage_img);
    const VkBuffer              uniform_buf  = fixture.objects.CreateBuffer();
    const VkBuffer              storage_buf  = fixture.objects.CreateBuffer();
    const VkBuffer              utex_buf     = fixture.objects.CreateBuffer();
    const VkBuffer              stex_buf     = fixture.objects.CreateBuffer();
    const VkBufferView          utex_view    = fixture.CreateBufferView(utex_buf);
    const VkBufferView          stex_view    = fixture.CreateBufferView(stex_buf);

    VkDescriptorImageInfo  sampled_info{ VK_NULL_HANDLE, sampled_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo  storage_img_info{ VK_NULL_HANDLE, storage_view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo uniform_buf_info{ uniform_buf, 0, 256 };
    VkDescriptorBufferInfo storage_buf_info{ storage_buf, 0, 256 };

    VkWriteDescriptorSet writes[5]{};
    writes[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                  nullptr,
                  fixture.descriptor_set,
                  0,
                  0,
                  1,
                  VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                  &sampled_info,
                  nullptr,
                  nullptr };
    writes[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                  nullptr,
                  fixture.descriptor_set,
                  0,
                  1,
                  1,
                  VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                  &storage_img_info,
                  nullptr,
                  nullptr };
    writes[2] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fixture.descriptor_set, 0,      2, 1,
                  VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,      nullptr, &uniform_buf_info,      nullptr };
    writes[3] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fixture.descriptor_set, 0,      3, 1,
                  VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,      nullptr, &storage_buf_info,      nullptr };
    writes[4] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                  nullptr,
                  fixture.descriptor_set,
                  0,
                  4,
                  1,
                  VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
                  nullptr,
                  nullptr,
                  &stex_view };
    // Element 6 remains unwritten; element 5 verifies uniform texel buffer is not marked modified.
    VkWriteDescriptorSet utex_write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                        nullptr,
                                        fixture.descriptor_set,
                                        0,
                                        5,
                                        1,
                                        VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,
                                        nullptr,
                                        nullptr,
                                        &utex_view };

    fixture.tracker.TrackUpdateDescriptorSets(5, writes, 0, nullptr);
    fixture.tracker.TrackUpdateDescriptorSets(1, &utex_write, 0, nullptr);

    fixture.tracker.TrackCmdBindDescriptorSets(
        cmd_buf, VK_PIPELINE_BIND_POINT_COMPUTE, VK_NULL_HANDLE, 0, 1, &fixture.descriptor_set, 0, nullptr);
    fixture.tracker.TrackCmdDispatch(cmd_buf, 1, 1, 1);

    const auto& modified = GetWrapper<CommandBufferWrapper>(cmd_buf)->modified_assets;
    CHECK(modified.count(GetWrapper<ImageWrapper>(storage_img)) == 1);
    CHECK(modified.count(GetWrapper<BufferWrapper>(storage_buf)) == 1);
    CHECK(modified.count(GetWrapper<BufferWrapper>(stex_buf)) == 1);
    CHECK(modified.count(GetWrapper<ImageWrapper>(sampled_img)) == 0);
    CHECK(modified.count(GetWrapper<BufferWrapper>(uniform_buf)) == 0);
    CHECK(modified.count(GetWrapper<BufferWrapper>(utex_buf)) == 0);

    // Overwrite slot 0 (SAMPLED_IMAGE -> STORAGE_TEXEL_BUFFER) and slot 3 (STORAGE_BUFFER -> UNIFORM_BUFFER),
    // then verify a fresh command buffer sees only the active mutable storage descriptors.
    const VkBuffer        replacement_stex_buf  = fixture.objects.CreateBuffer();
    const VkBufferView    replacement_stex_view = fixture.CreateBufferView(replacement_stex_buf);
    const VkCommandBuffer cmd_buf2              = fixture.objects.CreateCommandBuffer(pool);

    VkWriteDescriptorSet overwrites[2]{};
    overwrites[0] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                      nullptr,
                      fixture.descriptor_set,
                      0,
                      0,
                      1,
                      VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
                      nullptr,
                      nullptr,
                      &replacement_stex_view };
    overwrites[1] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, fixture.descriptor_set, 0,      3, 1,
                      VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,      nullptr, &uniform_buf_info,      nullptr };

    fixture.tracker.TrackUpdateDescriptorSets(2, overwrites, 0, nullptr);
    fixture.tracker.TrackCmdBindDescriptorSets(
        cmd_buf2, VK_PIPELINE_BIND_POINT_COMPUTE, VK_NULL_HANDLE, 0, 1, &fixture.descriptor_set, 0, nullptr);
    fixture.tracker.TrackCmdDispatch(cmd_buf2, 1, 1, 1);

    const auto& binding = fixture.Binding0();
    CHECK(binding.mutable_type[0] == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER);
    CHECK(binding.storage_texel_buffer_views[0] == replacement_stex_view);
    CHECK(binding.mutable_type[3] == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    CHECK(binding.buffers[3].buffer == uniform_buf);

    const auto& modified2 = GetWrapper<CommandBufferWrapper>(cmd_buf2)->modified_assets;
    CHECK(modified2.count(GetWrapper<BufferWrapper>(replacement_stex_buf)) == 1);
    CHECK(modified2.count(GetWrapper<ImageWrapper>(storage_img)) == 1);
    CHECK(modified2.count(GetWrapper<BufferWrapper>(stex_buf)) == 1);
    CHECK(modified2.count(GetWrapper<BufferWrapper>(storage_buf)) == 0);
}
