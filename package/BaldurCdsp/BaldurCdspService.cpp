/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Adapted from Baldur for Xiaomi Pad 6S Pro (sheng, SM8550)
 * IOKit Service ("BaldurCdsp") & UserClient ("BaldurCdspUserClient") exposing
 * zero-copy Hexagon HTP v73 FastRPC sessions to macOS userspace (libcdsprpc.dylib).
 */
#include <mach/kmod.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>

#include "BaldurCdsp.h"
#include "BaldurCdspAbi.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" void baldur_cdsp_meta_init(void)
    __asm__("__GLOBAL__sub_I_BaldurCdspService.cpp");

class BaldurCdsp : public IOService {
	OSDeclareDefaultStructors(BaldurCdsp)
public:
	bool configureCdsp() {
		setName("BaldurCdsp");
		return setProperty("IOClass", "BaldurCdsp") &&
		       setProperty("IOUserClientClass", "BaldurCdspUserClient") &&
		       setProperty("BaldurCdspAbiVersion", static_cast<uint64_t>(BALDUR_CDSP_ABI_VERSION), 32U) &&
		       setProperty("BaldurCdspArch", "Hexagon-HTP-v73");
	}
};
OSDefineMetaClassAndStructors(BaldurCdsp, IOService)

class BaldurCdspUserClient : public IOUserClient {
	OSDeclareDefaultStructors(BaldurCdspUserClient)
	IOLock *gate_ = nullptr;
	void *sess_ = nullptr;

	void closeSession() {
		if (!gate_) return;
		/* Wait for the current invocation/map, detach once, then drop the
		 * client gate before synchronous INIT_RELEASE and termination. */
		IOLockLock(gate_);
		void *session = sess_;
		sess_ = nullptr;
		IOLockUnlock(gate_);
		if (session) baldur_cdsp_session_close(session);
	}
public:
	bool initWithTask(task_t task, void *security, UInt32 type, OSDictionary *properties) override {
		if (!IOUserClient::initWithTask(task, security, type, properties)) {
			return false;
		}
		gate_ = IOLockAlloc();
		return gate_ != nullptr;
	}

	bool start(IOService *provider) override {
		if (!OSDynamicCast(BaldurCdsp, provider) || !IOUserClient::start(provider)) {
			return false;
		}
		sess_ = baldur_cdsp_session_open();
		return sess_ != nullptr;
	}

	IOReturn clientClose() override {
		closeSession();
		terminate();
		return kIOReturnSuccess;
	}

	void free() override {
		closeSession();
		if (gate_) IOLockFree(gate_);
		IOUserClient::free();
	}

	/* Zero-copy mapping of an allocated CDSP SMMU DMA buffer into caller's task. */
	IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override {
		if (type == 0U || !options || !memory) {
			return kIOReturnBadArgument;
		}
		IOLockLock(gate_);
		auto *desc = static_cast<IOBufferMemoryDescriptor *>(
		    baldur_cdsp_session_lookup_dma_desc(sess_, type));
		IOLockUnlock(gate_);
		if (!desc) {
			return kIOReturnNotFound;
		}
		*options = kIOMapDefaultCache; /* compute-cb@1 is dma-coherent WBWA */
		*memory  = desc;               /* caller consumes retained reference */
		return kIOReturnSuccess;
	}

	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	                        IOExternalMethodDispatch *, OSObject *, void *) override {
		IOLockLock(gate_);
		IOReturn ret = dispatchLocked(selector, args);
		IOLockUnlock(gate_);
		return ret;
	}

private:
	IOReturn dispatchLocked(uint32_t selector, IOExternalMethodArguments *args) {
		if (!sess_ || !args) return kIOReturnBadArgument;

		switch (selector) {
		case BALDUR_CDSP_SEL_GET_STATUS: {
			if (!args->structureOutput ||
			    args->structureOutputSize < sizeof(struct baldur_cdsp_status_out)) {
				return kIOReturnBadArgument;
			}
			auto *out = static_cast<struct baldur_cdsp_status_out *>(args->structureOutput);
			const int rc = baldur_cdsp_get_status(out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnError;
		}
		case BALDUR_CDSP_SEL_INIT_ATTACH:
		case BALDUR_CDSP_SEL_INIT_CREATE: {
			if (!args->structureInput || args->structureInputSize != sizeof(struct baldur_cdsp_attach_req) ||
			    !args->structureOutput || args->structureOutputSize < sizeof(struct baldur_cdsp_attach_out)) {
				return kIOReturnBadArgument;
			}
			const auto *req = static_cast<const struct baldur_cdsp_attach_req *>(args->structureInput);
			auto *out = static_cast<struct baldur_cdsp_attach_out *>(args->structureOutput);
			const int rc = (selector == BALDUR_CDSP_SEL_INIT_ATTACH)
			    ? baldur_cdsp_session_attach(sess_, req, out)
			    : baldur_cdsp_session_create_pd(sess_, req, out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnIOError;
		}
		case BALDUR_CDSP_SEL_ALLOC_DMA: {
			if (!args->structureInput || args->structureInputSize != sizeof(struct baldur_cdsp_alloc_dma_req) ||
			    !args->structureOutput || args->structureOutputSize < sizeof(struct baldur_cdsp_alloc_dma_out)) {
				return kIOReturnBadArgument;
			}
			const auto *req = static_cast<const struct baldur_cdsp_alloc_dma_req *>(args->structureInput);
			auto *out = static_cast<struct baldur_cdsp_alloc_dma_out *>(args->structureOutput);
			const int rc = baldur_cdsp_session_alloc_dma(sess_, req->size, out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnNoMemory;
		}
		case BALDUR_CDSP_SEL_IMPORT_INPUT: {
			if (!args->structureInput || args->structureInputSize != sizeof(struct baldur_cdsp_import_input_req) ||
			    !args->structureOutput || args->structureOutputSize < sizeof(struct baldur_cdsp_alloc_dma_out)) {
				return kIOReturnBadArgument;
			}
			auto *req = static_cast<const struct baldur_cdsp_import_input_req *>(args->structureInput);
			auto *out = static_cast<struct baldur_cdsp_alloc_dma_out *>(args->structureOutput);
			const int rc = baldur_cdsp_session_import_input(sess_, req->address, req->size, out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnNoMemory;
		}
		case BALDUR_CDSP_SEL_FREE_DMA: {
			if (!args->structureInput || args->structureInputSize != sizeof(struct baldur_cdsp_free_dma_req)) {
				return kIOReturnBadArgument;
			}
			const auto *req = static_cast<const struct baldur_cdsp_free_dma_req *>(args->structureInput);
			const int rc = baldur_cdsp_session_free_dma(sess_, req->handle);
			return rc == 0 ? kIOReturnSuccess : kIOReturnNotFound;
		}
		case BALDUR_CDSP_SEL_DIRECT_PLAN:
		case BALDUR_CDSP_SEL_INVOKE: {
			if (!args->structureInput || args->structureInputSize != sizeof(struct baldur_cdsp_invoke_req) ||
			    !args->structureOutput || args->structureOutputSize < sizeof(struct baldur_cdsp_invoke_out)) {
				return kIOReturnBadArgument;
			}
			const auto *req = static_cast<const struct baldur_cdsp_invoke_req *>(args->structureInput);
			auto *out = static_cast<struct baldur_cdsp_invoke_out *>(args->structureOutput);
			const int rc = selector == BALDUR_CDSP_SEL_DIRECT_PLAN ?
                baldur_cdsp_session_direct(sess_, req, out) :
                baldur_cdsp_session_invoke(sess_, req, out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnIOError;
		}
		case BALDUR_CDSP_SEL_GET_DSP_INFO: {
			if (!args->structureOutput || args->structureOutputSize < sizeof(struct baldur_cdsp_dsp_info_out)) {
				return kIOReturnBadArgument;
			}
			auto *out = static_cast<struct baldur_cdsp_dsp_info_out *>(args->structureOutput);
			const int rc = baldur_cdsp_session_get_dsp_info(sess_, out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnIOError;
		}
		case BALDUR_CDSP_SEL_MEM_MAP:
		case BALDUR_CDSP_SEL_MEM_UNMAP: {
			if (!args->structureInput || args->structureInputSize != sizeof(struct baldur_cdsp_mem_map_req) ||
			    !args->structureOutput || args->structureOutputSize < sizeof(struct baldur_cdsp_mem_map_out)) {
				return kIOReturnBadArgument;
			}
			const auto *req = static_cast<const struct baldur_cdsp_mem_map_req *>(args->structureInput);
			auto *out = static_cast<struct baldur_cdsp_mem_map_out *>(args->structureOutput);
			const int rc = baldur_cdsp_session_mem_map(sess_, req,
			    selector == BALDUR_CDSP_SEL_MEM_UNMAP, out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnIOError;
		}
		case BALDUR_CDSP_SEL_LISTENER_START: {
			if (!args->structureInput || args->structureInputSize != sizeof(struct baldur_cdsp_listener_req) ||
			    !args->structureOutput || args->structureOutputSize < sizeof(struct baldur_cdsp_listener_out)) {
				return kIOReturnBadArgument;
			}
			const auto *req = static_cast<const struct baldur_cdsp_listener_req *>(args->structureInput);
			auto *out = static_cast<struct baldur_cdsp_listener_out *>(args->structureOutput);
			const int rc = baldur_cdsp_session_listener_start(sess_, req, out);
			args->structureOutputSize = sizeof(*out);
			return rc == 0 ? kIOReturnSuccess : kIOReturnIOError;
		}
		default:
			return kIOReturnUnsupported;
		}
	}
};
OSDefineMetaClassAndStructors(BaldurCdspUserClient, IOUserClient)

extern "C" bool
baldur_cdsp_service_publish(void)
{
	// Called once by the sole cold-boot self-test thread. Never re-run
	// static constructors after a failed postModLoad.
	static uint32_t attempted = 0U;
	if (__atomic_exchange_n(&attempted, 1U, __ATOMIC_ACQ_REL)) return false;
	IOService *provider = IOService::getPlatform();
	if (!provider) return false;
	void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
	if (!handle) {
		printf("BALDUR-CDSP: preModLoad failed\n");
		return false;
	}
	baldur_cdsp_meta_init();
	const OSReturn rc = OSMetaClass::postModLoad(handle);
	if (rc != kOSReturnSuccess) {
		printf("BALDUR-CDSP: postModLoad failed 0x%x\n", (unsigned)rc);
		return false;
	}
	// IOServiceMatching and IOServiceOpen require both names in the registry.
	const auto registered = [](const OSMetaClass *meta) {
		const OSSymbol *name = meta->getClassNameSymbol();
		return name && OSMetaClass::getMetaClassWithName(name) == meta;
	};
	if (!registered(BaldurCdsp::metaClass) || !registered(BaldurCdspUserClient::metaClass)) {
		printf("BALDUR-CDSP: metaclass lookup failed\n");
		return false;
	}
	BaldurCdsp *svc = OSTypeAlloc(BaldurCdsp);
	if (!svc || !svc->init() || !svc->configureCdsp() || !svc->attach(provider)) {
		if (svc) svc->release();
		return false;
	}
	if (!svc->start(provider)) {
		svc->detach(provider);
		svc->release();
		return false;
	}
	svc->registerService(kIOServiceSynchronous);
	const bool published = (svc->getState() & kIOServiceRegisteredState) && !svc->isInactive();
	if (!published) svc->terminate();
	svc->release(); // The registry retains an attached service.
	return published;
}
