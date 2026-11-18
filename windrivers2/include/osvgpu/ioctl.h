/* Shared handshake result. The kernel driver fills this. Userspace only prints it. */
#ifndef OSVGPU_IOCTL_H
#define OSVGPU_IOCTL_H

#include <stdint.h>

#define OSVGPU_IOCTL_HANDSHAKE 0x0022e000u
/* Read the retained send and receive pages and the send shadow registers.
 * Input is two little-endian PFNs, or those two plus a message PFN.
 * This ioctl does not write the ring or the messaging block. */
#define OSVGPU_IOCTL_PEEK 0x0022e004u
#define OSVGPU_PEEK_MESSAGE_BYTES 12u
/* Post function 2 into the message PFN the host already maps.
 * Seven little-endian dwords: send, recv, lo, hi, put, get, message.
 * The driver does not allocate a page, clear the ring, or write get. */
#define OSVGPU_IOCTL_ALLOC_ROOT 0x0022e008u
#define OSVGPU_ALLOC_ROOT_INPUT_BYTES 28u
/* Post function 32 into the message PFN the host already maps.
 * Same seven dwords as ALLOC_ROOT. The page must still hold the
 * function-2 reply: signature, length 0x8c, function 2, result 0,
 * private still pending, sequence 3. */
#define OSVGPU_IOCTL_SHARE_DEVICE 0x0022e00cu
#define OSVGPU_SHARE_DEVICE_INPUT_BYTES 28u
/* Post function 19 into the message PFN the host already maps.
 * Same seven dwords. The page must still hold the function-32 reply:
 * signature, length 0x60, function 32, result 0, private still pending,
 * sequence 4. */
#define OSVGPU_IOCTL_SUBDEVICE 0x0022e010u
#define OSVGPU_SUBDEVICE_INPUT_BYTES 28u
/* Post function 51 into the message PFN the host already maps.
 * Same seven dwords. The page must still hold the function-19 reply:
 * signature, length 0x48, function 19, result 0, private still pending,
 * sequence 5. */
#define OSVGPU_IOCTL_STATIC_INFO 0x0022e014u
#define OSVGPU_STATIC_INFO_INPUT_BYTES 28u
/* Post function 4 into the message PFN the host already maps.
 * Same seven dwords. The page must still hold the function-51 reply:
 * signature, length 0xf80, function 51, result 0, private still pending,
 * sequence 6. The driver allocates one more page, writes its page number
 * at message offset 0x58, and does not free that page. */
#define OSVGPU_IOCTL_ALLOC_MEMORY 0x0022e018u
#define OSVGPU_ALLOC_MEMORY_INPUT_BYTES 28u
/* Post function 5 into the message PFN the host already maps.
 * Same seven dwords. The page must still hold the function-5 reply
 * whose result is 0x29 (NV_ERR_INVALID_FLAGS from flags 0): signature,
 * length 0x58, function 5, result 0x29, private still pending,
 * sequence 8. */
#define OSVGPU_IOCTL_ALLOC_CTX 0x0022e01cu
#define OSVGPU_ALLOC_CTX_INPUT_BYTES 28u
/* Post a second function 4 into the message PFN the host already maps.
 * Same seven dwords. The page must still hold the function-5 success
 * reply: signature, length 0x58, function 5, result 0, private still
 * pending, sequence 9. hMemory is 0xc1d30002. The new page stays. */
#define OSVGPU_IOCTL_ALLOC_USERD 0x0022e020u
#define OSVGPU_ALLOC_USERD_INPUT_BYTES 28u
/* Post a third function 4. The page must still hold the second
 * function-4 reply: signature, length 0x58, function 4, result 0,
 * private still pending, sequence 10. hMemory is 0xc1d30003. */
#define OSVGPU_IOCTL_ALLOC_GPFIFO 0x0022e024u
#define OSVGPU_ALLOC_GPFIFO_INPUT_BYTES 28u
/* Post function 9 class 0x90f1. The page must still hold the third
 * function-4 reply: signature, length 0x58, function 4, result 0,
 * private still pending, sequence 11. hObject is 0xc1d60001. */
#define OSVGPU_IOCTL_ALLOC_VAS 0x0022e028u
#define OSVGPU_ALLOC_VAS_INPUT_BYTES 28u
/* Post function 52 class 0x50a0. The page must still hold the
 * function-9 reply: signature, length 0x70, function 9, result 0,
 * private still pending, sequence 12. hMemory is 0xc1d90001.
 * hVASpace is 0xc1d60001. No page is allocated. */
#define OSVGPU_IOCTL_ALLOC_VIRTMEM 0x0022e02cu
#define OSVGPU_ALLOC_VIRTMEM_INPUT_BYTES 28u
/* Post function 14. The page must still hold the function-52 reply:
 * signature, length 0x80, function 52, result 0, private still
 * pending, sequence 13. hDma is 0xc1d90001. hMemory is 0xc1d30001. */
#define OSVGPU_IOCTL_MAP_DMA 0x0022e030u
#define OSVGPU_MAP_DMA_INPUT_BYTES 28u
/* Post function 9 class 0xa06c. The page must still hold the
 * function-14 reply: signature, length 0x58, function 14, result 0,
 * private still pending, sequence 14. hObject is 0xc1d70001. */
#define OSVGPU_IOCTL_ALLOC_TSG 0x0022e034u
#define OSVGPU_ALLOC_TSG_INPUT_BYTES 28u
/* One little-endian mode. Mode 1 writes the send low descriptor, then
 * the receive low descriptor, and does not touch the high dwords, put,
 * or the doorbell. Mode 2 rings the doorbell for the function 9 that is
 * already in the message page. Neither mode encodes a message. */
#define OSVGPU_IOCTL_REARM_RINGS 0x0022e038u
#define OSVGPU_REARM_INPUT_BYTES 4u
#define OSVGPU_REARM_MODE_LO 1u
#define OSVGPU_REARM_MODE_KICK 2u
/* Replay function 1 on the message page the host already maps.
 * No input. The send cursor must already be put == get == 0x78 and the
 * message must be the function-9 reply with result 0x56. */
#define OSVGPU_IOCTL_POST_GUEST_INFO 0x0022e03cu
/* Post function 9 class 0xa06c again after function 1 returns 0.
 * No input. The send cursor must be put == get == 0x80. */
#define OSVGPU_IOCTL_POST_TSG 0x0022e040u
/* Post function 2 after that class-0xa06c reply is 0xff000005.
 * No input. The send cursor must be put == get == 0x88. The miss is
 * hClient in the client list, so this is the only message posted. */
#define OSVGPU_IOCTL_POST_ROOT 0x0022e044u
/* Post function 32 after that function 2 returns 0. No input. The
 * send cursor must be put == get == 0x90. The next function-9 miss
 * is hParent in this client's object list. */
#define OSVGPU_IOCTL_POST_SHARE 0x0022e048u
/* Post function 9 class 0x90f1 after function 32 returns 0.
 * No input. The send cursor must be put == get == 0x98. */
#define OSVGPU_IOCTL_POST_VAS 0x0022e04cu
/* Post function 9 class 0xa06c again. The previous reply is result
 * 0x1f at put == get == 0xa8. engineType on the wire is graphics (1). */
#define OSVGPU_IOCTL_POST_TSG3 0x0022e050u
/* Post function 9 class 0x9067 after that class 0xa06c returns 0.
 * No input. The send cursor must be put == get == 0xb0. The parent
 * on the wire is the channel group, not the device. */
#define OSVGPU_IOCTL_POST_CTX 0x0022e054u
/* Post function 4 after that class 0x9067 returns 0. No input.
 * The send cursor must be put == get == 0xb8. */
#define OSVGPU_IOCTL_POST_MEM 0x0022e058u
/* Post function 5 after that function 4 returns 0. No input.
 * The send cursor must be put == get == 0xc0. */
#define OSVGPU_IOCTL_POST_DMA 0x0022e05cu
/* Post a second function 4 after that function 5 returns 0. No input.
 * The send cursor must be put == get == 0xc8. */
#define OSVGPU_IOCTL_POST_USERD 0x0022e060u
/* Post a third function 4 after that USERD page returns 0. No input.
 * The send cursor must be put == get == 0xd0. */
#define OSVGPU_IOCTL_POST_GPFIFO 0x0022e064u
/* Post function 52 after that GPFIFO page returns 0. No input.
 * The send cursor must be put == get == 0xd8. */
#define OSVGPU_IOCTL_POST_VIRT 0x0022e068u
/* Post function 14 after that function 52 returns 0. No input.
 * The send cursor must be put == get == 0xe0. The mapped page is
 * the GPFIFO, at the GPU offset function 52 wrote. */
#define OSVGPU_IOCTL_POST_MAP 0x0022e06cu
/* Post one function 4 pushbuffer after that function 14 returns 0.
 * No input. The send cursor must be put == get == 0xe8. The page is
 * new and is not the GPFIFO. */
#define OSVGPU_IOCTL_POST_PUSH 0x0022e070u
/* Post a second function 52 after that pushbuffer page returns 0.
 * No input. The send cursor must be put == get == 0xf0. The handle
 * is not the GPFIFO virtual object. */
#define OSVGPU_IOCTL_POST_PUSH_VIRT 0x0022e074u
/* Post function 14 after that second function 52 returns 0. No input.
 * The send cursor must be put == get == 0xf8. The mapped page is the
 * pushbuffer, at GPU offset 0x100040000. */
#define OSVGPU_IOCTL_POST_PUSH_MAP 0x0022e078u
/* Post function 6 after that pushbuffer map returns 0. No input.
 * The send cursor must be put == get == 0x100. The parent is the
 * channel group. Scheduling is delayed. */
#define OSVGPU_IOCTL_POST_CHANNEL 0x0022e07cu
/* Post function 97 after that channel returns 0. No input.
 * The send cursor must be put == get == 0x108. The object is the
 * channel. bEnable is 1. The plugin leaves bSkipSubmit 0. */
#define OSVGPU_IOCTL_POST_SCHEDULE 0x0022e080u
/* Post function 186 after that schedule returns 0. No input.
 * The send cursor must be put == get == 0x110. The object is the
 * channel. The host writes the work-submit token at message +0x28. */
#define OSVGPU_IOCTL_POST_TOKEN 0x0022e084u
/* Write one host semaphore release and ring the usermode doorbell.
 * No input. The send cursor must still be the function-186 reply,
 * put == get == 0x118, and message+0x28 must be token 0x58.
 * This ioctl does not post an RPC. */
#define OSVGPU_IOCTL_POST_SEMA 0x0022e088u
/* Write a second host semaphore release into GPFIFO slot 1 and ring
 * the usermode doorbell once for that new entry. No input. The send
 * cursor must still be the function-186 reply, put == get == 0x118,
 * and message+0x28 must still be token 0x58. The first release must
 * still be intact. This ioctl does not post an RPC. */
#define OSVGPU_IOCTL_POST_SEMA2 0x0022e08cu
/* Post function 9 for KEPLER_INLINE_TO_MEMORY_B after the second
 * semaphore. No input. The send cursor must still be the function-186
 * reply, put == get == 0x118. param_len is 0. The parent is the
 * channel. This does not write the pushbuffer. */
#define OSVGPU_IOCTL_POST_I2M 0x0022e090u
/* Submit the inline copy on GPFIFO slot 2 and ring the usermode
 * doorbell once. No input. The send cursor must be the function-9
 * reply for class 0xa140, put == get == 0x120, result 0. Both earlier
 * semaphore releases must still be intact. */
#define OSVGPU_IOCTL_POST_COPY 0x0022e094u
/* Post function 9 for ADA_A after the inline-memory alloc returned
 * 0x57. No input. The send cursor must be that reply, put == get ==
 * 0x120. The parameter block is 16 bytes. This does not write the
 * pushbuffer. */
#define OSVGPU_IOCTL_POST_GR 0x0022e098u
/* Submit the inline copy bound to the Ada object on GPFIFO slot 2.
 * No input. The send cursor must be the function-9 reply for class
 * 0xc997, put == get == 0x128, result 0. */
#define OSVGPU_IOCTL_POST_GR_COPY 0x0022e09cu
/* Post function 9 for a second channel group on COPY0 after the Ada
 * alloc returned 0x57. No input. The send cursor must be that reply,
 * put == get == 0x128. engineType is 9. This does not write the
 * pushbuffer and does not ring the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_TSG 0x0022e0a0u
/* Post function 4 for a USERD page on the COPY0 group after that
 * group returns 0. No input. The send cursor must be that reply,
 * put == get == 0x130, object 0xc1d70002, class 0xa06c, engine 9.
 * The page is a new guest page. This does not write the graphics
 * pushbuffer and does not ring the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_USERD 0x0022e0a4u
/* Post function 4 for a GPFIFO page after the COPY0 USERD returns 0.
 * No input. The send cursor must be that reply, put == get == 0x138,
 * hMemory 0xc1d30005, PFN 0x27fe3b. The page is a new guest page.
 * This does not write the graphics pushbuffer and does not ring the
 * channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_GPFIFO 0x0022e0a8u
/* Post function 52 for a virtual page after the COPY0 GPFIFO returns
 * 0. No input. The send cursor must be that reply, put == get ==
 * 0x140, hMemory 0xc1d30006, PFN 0x27fe3a. The host chooses the GPU
 * offset. This does not map the page and does not ring the channel
 * doorbell. */
#define OSVGPU_IOCTL_POST_CE_VIRT 0x0022e0acu
/* Post function 14 after that virtual page returns 0x100080000.
 * No input. The send cursor must be that reply, put == get ==
 * 0x148. hDma is 0xc1d90003 and hMemory is 0xc1d30006. This does
 * not ring the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_MAP 0x0022e0b0u
/* Post function 6 for a channel on the COPY0 group after that map
 * returns 0. No input. The send cursor must be that reply, put ==
 * get == 0x150, hDma 0xc1d90003, mapped at 0x100080000. hContextShare
 * is 0. This does not ring the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_CHANNEL 0x0022e0b4u
/* Post function 97 for the COPY0 channel after that alloc returns 0.
 * No input. The send cursor must be that reply, put == get == 0x158,
 * object 0xc1d50002. Command is 0xa06f0103 and bEnable is 1. This
 * does not schedule the graphics channel and does not ring the
 * channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_SCHEDULE 0x0022e0b8u
/* Post function 186 for the COPY0 channel after that schedule
 * returns 0. No input. The send cursor must be that reply, put ==
 * get == 0x160, object 0xc1d50002, command 0xa06f0103. The token
 * dword is left 0. This does not write token 0x58 and does not ring
 * the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_TOKEN 0x0022e0bcu
/* Post function 4 for a COPY0 pushbuffer after that token returns
 * 0x59. No input. The send cursor must be that reply, put == get ==
 * 0x168, object 0xc1d50002. The page is new. This does not map it
 * and does not ring the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_PUSH 0x0022e0c0u
/* Post function 52 for the COPY0 pushbuffer after that page returns
 * 0. No input. The send cursor must be that reply, put == get ==
 * 0x170, hMemory 0xc1d30007, PFN 0x27fe39. The host chooses the GPU
 * offset. This does not map the page and does not ring the channel
 * doorbell. */
#define OSVGPU_IOCTL_POST_CE_PUSH_VIRT 0x0022e0c4u
/* Post function 14 after that virtual page returns 0x1000c0000.
 * No input. The send cursor must be that reply, put == get ==
 * 0x178. hDma is 0xc1d90004 and hMemory is 0xc1d30007. This does
 * not ring the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_PUSH_MAP 0x0022e0c8u
/* Post function 9 for AMPERE_DMA_COPY_B after that map returns 0.
 * No input. The send cursor must be that reply, put == get ==
 * 0x180, hDma 0xc1d90004, hMemory 0xc1d30007, mapped at
 * 0x1000c0000. The parent is channel 0xc1d50002. param_len is 8,
 * version is 0, and engineInstance is 0. This does not write the
 * pushbuffer and does not ring the channel doorbell. */
#define OSVGPU_IOCTL_POST_CE_COPY 0x0022e0ccu
/* Write one host semaphore release on the COPY0 channel and ring
 * its usermode doorbell once. No input. The send cursor must be the
 * function-9 reply for class 0xc7b5, put == get == 0x188, result 0.
 * The COPY0 pushbuffer, GPFIFO, and USERD must still be zero. This
 * ioctl does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_SEMA 0x0022e0d0u
/* Write one 0xc7b5 copy on COPY0 GPFIFO slot 1 and ring token 0x59
 * once. No input. The send cursor must still be the function-9 reply,
 * put == get == 0x188. The host semaphore at byte 0 must have landed,
 * GPGet and GPPut must be 1, and slot 1 must be zero. This does not
 * post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA 0x0022e0d4u
/* Write one more 0xc7b5 copy on COPY0 GPFIFO slot 2 and ring token
 * 0x59 once. No input. The first copy must already have landed:
 * byte 0x200 holds 0x53515541, GPGet and GPPut are 2, and slot 2
 * is zero. This does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA2 0x0022e0d8u
/* Function 4 for one new system page, hMemory 0xc1d30008. No input.
 * The second COPY0 copy must already have landed, and put == get
 * == 0x188. The allocator chooses the PFN and the post rejects a
 * PFN that is already in use. This does not submit a method and
 * does not write token 0x59 or token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DST 0x0022e0dcu
/* Function 52 for virtual object 0xc1d90005. No input. Function 4
 * for hMemory 0xc1d30008 must already have returned 0 at put 0x190.
 * The host chooses the GPU offset. This does not map the page and
 * does not write token 0x59 or token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DST_VIRT 0x0022e0e0u
/* Function 14 maps hMemory 0xc1d30008 through hDma 0xc1d90005 at
 * 0x100100000. No input. Function 52 must already have returned
 * that offset at put 0x198. This does not submit a method and
 * does not write token 0x59 or token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DST_MAP 0x0022e0e4u
/* Write one 0xc7b5 copy on COPY0 GPFIFO slot 3 and ring token 0x59
 * once. No input. The destination page must be mapped at
 * 0x100100000 and still read zero. This does not post an RPC and
 * does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA3 0x0022e0e8u
/* Write one 0xc7b5 copy on COPY0 GPFIFO slot 4 and ring token 0x59
 * once. No input. Slot 3 must already have landed 0x53515541 at
 * byte 0 of the destination page. Byte 4 of that page must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA4 0x0022e0ecu
/* Write one 0xc7b5 copy on COPY0 GPFIFO slot 5 and ring token 0x59
 * once. No input. Slot 4 must already have landed 0x53515544 at
 * byte 4 of the destination page. Byte 8 of that page must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA5 0x0022e0f0u
/* Write one 0xc7b5 copy on COPY0 GPFIFO slot 6 and ring token 0x59
 * once. No input. Slot 5 must already have landed 0x53515545 at
 * byte 8 of the destination page. Byte 12 of that page must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA6 0x0022e0f4u
/* Write one 0xc7b5 copy on COPY0 GPFIFO slot 7 and ring token 0x59
 * once. No input. Slot 6 must already have landed 0x53515546 at
 * byte 12 of the destination page. Byte 16 of that page must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA7 0x0022e0f8u
/* Write one 0xc7b5 copy on COPY0 GPFIFO slot 8 and ring token 0x59
 * once. No input. Slot 7 must already have landed 0x53515547 at
 * byte 16 of the destination page. Byte 20 of that page must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA8 0x0022e0fcu
/* Write one 16-byte 0xc7b5 copy on COPY0 GPFIFO slot 9 and ring
 * token 0x59 once. No input. Slot 8 must already have landed
 * 0x53515548 at byte 20. Bytes 32 through 44 must still read zero.
 * This does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA9 0x0022e100u
/* Write one 16-byte 0xc7b5 copy on COPY0 GPFIFO slot 10 and ring
 * token 0x59 once. No input. Slot 9 must already have landed the
 * four dwords at byte 32. Bytes 64 through 76 must still read zero.
 * This does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA10 0x0022e104u
/* Write one 16-byte 0xc7b5 copy on COPY0 GPFIFO slot 11 and ring
 * token 0x59 once. No input. Slot 10 must already have landed the
 * four dwords at byte 64. Bytes 96 through 108 must still read
 * zero. This does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA11 0x0022e108u
/* Write one 16-byte 0xc7b5 copy on COPY0 GPFIFO slot 12 and ring
 * token 0x59 once. No input. Slot 11 must already have landed the
 * four dwords at byte 96. Bytes 128 through 140 must still read
 * zero. This does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA12 0x0022e10cu
/* Write one 64-byte 0xc7b5 copy on COPY0 GPFIFO slot 13 and ring
 * token 0x59 once. No input. Slot 12 must already have landed the
 * four dwords at byte 128. Bytes 160 through 192 must still read
 * zero. This does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA13 0x0022e110u
/* Allocate a second system page with function 4. No input. The
 * live ring must still be the function 14 reply at put 0x1a0.
 * The new handle is 0xc1d30009. This does not ring token 0x59. */
#define OSVGPU_IOCTL_POST_CE_DST2 0x0022e114u
/* Reserve a GPU page for 0xc1d30009 with function 52. No input.
 * The live ring must still be the function 4 reply at put 0x1a8.
 * The new virtual object is 0xc1d90006. The host chooses the
 * offset. This does not ring token 0x59. */
#define OSVGPU_IOCTL_POST_CE_DST2_VIRT 0x0022e118u
/* Map 0xc1d30009 through 0xc1d90006 at 0x100140000 with function
 * 14. No input. The live ring must still be the function 52 reply
 * at put 0x1b0. This does not ring token 0x59. */
#define OSVGPU_IOCTL_POST_CE_DST2_MAP 0x0022e11cu
/* Copy sixteen bytes from GPU VA 0x100100000 to GPU VA 0x100140000
 * on COPY0 GPFIFO slot 14 and ring token 0x59 once. No input. The
 * live ring must still be the function 14 reply at put 0x1b8. The
 * second page must still read zero. This does not post an RPC and
 * does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA14 0x0022e120u
/* Copy sixteen bytes from GPU VA 0x100140000 to GPU VA 0x100100100
 * on COPY0 GPFIFO slot 15 and ring token 0x59 once. No input. Slot
 * 14 must already have landed the four dwords at the start of
 * 0x27fe37. Bytes 256 through 268 of 0x27fe38 must still read zero.
 * This does not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA15 0x0022e124u
/* Copy 256 bytes from GPU VA 0x100100000 to GPU VA 0x100140100
 * on COPY0 GPFIFO slot 16 and ring token 0x59 once. No input.
 * Byte 256 of 0x27fe37 must still read zero. This does not post
 * an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA16 0x0022e128u
/* Copy one page from GPU VA 0x100100000 to GPU VA 0x100140000
 * on COPY0 GPFIFO slot 17 and ring token 0x59 once. No input.
 * Byte 16 of 0x27fe37 must still read zero. This does not post
 * an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_DMA17 0x0022e12cu
/* Allocate a second COPY0 push page with function 4. No input.
 * The live ring must still be the function 14 reply at put 0x1b8.
 * The new handle is 0xc1d3000a. PFN 0x27fe37 is rejected. This
 * does not ring token 0x59. */
#define OSVGPU_IOCTL_POST_CE_PUSH2 0x0022e130u
/* Reserve a GPU page for 0xc1d3000a with function 52. No input.
 * The live ring must still be the function 4 reply at put 0x1c0.
 * The new virtual object is 0xc1d90007. The host chooses the
 * offset. This does not ring token 0x59. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_VIRT 0x0022e134u
/* Map 0xc1d3000a through 0xc1d90007 at 0x100180000 with function
 * 14. No input. The live ring must still be the function 52 reply
 * at put 0x1c8. This does not ring token 0x59. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_MAP 0x0022e138u
/* Write one host release at byte 0 of the second COPY0 push page
 * and ring token 0x59 once. No input. The live ring must still be
 * the function 14 reply at put 0x1d0. GPFIFO slot 18 must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_SEMA 0x0022e13cu
/* Copy sixteen bytes from GPU VA 0x100100000 to GPU VA
 * 0x100180100 on the second COPY0 push page and ring token 0x59
 * once. No input. Methods start at byte 0x60. GPFIFO slot 19
 * must still read zero. This does not post an RPC and does not
 * write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_DMA 0x0022e140u
/* Copy sixty-four bytes from GPU VA 0x100100000 to GPU VA
 * 0x100180200 on the second COPY0 push page and ring token 0x59
 * once. No input. Methods start at byte 0x110. GPFIFO slot 20
 * must still read zero. This does not post an RPC and does not
 * write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_DMA64 0x0022e144u
/* Copy 256 bytes from GPU VA 0x100100000 to GPU VA 0x100180300
 * on the second COPY0 push page and ring token 0x59 once. No
 * input. Methods start at byte 0x240. GPFIFO slot 21 must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_DMA256 0x0022e148u
/* Copy 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100180500
 * on the second COPY0 push page and ring token 0x59 once. No
 * input. Methods start at byte 0x400. GPFIFO slot 22 must still
 * read zero. This does not post an RPC and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_DMA1024 0x0022e14cu
/* Copy 512 bytes from GPU VA 0x100180500 to GPU VA 0x100180a00
 * and ring token 0x59 once. No input. Methods start at byte
 * 0x900. GPFIFO slot 23 must still read zero. This does not post
 * an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_SRC512 0x0022e150u
/* Copy 256 bytes from GPU VA 0x100180a00 to GPU VA 0x100180d00
 * and ring token 0x59 once. No input. Methods start at byte
 * 0xc00. GPFIFO slot 24 must still read zero. This does not post
 * an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_SRC256 0x0022e154u
/* Copy 256 bytes from GPU VA 0x100180d00 to GPU VA 0x100180f00
 * and ring token 0x59 once. No input. Methods start at byte
 * 0xe00. GPFIFO slot 25 must still read zero. This does not post
 * an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH2_TAIL 0x0022e158u
/* Function 4 for one new system page, handle 0xc1d3000b. No input.
 * The live ring is the function 14 reply at put 0x1d0. PFN 0x27fe36
 * and PFNs 0x27fe37 through 0x27fe3f are rejected. This does not ring
 * token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3 0x0022e15cu
/* Function 52 for the third system page, virtual handle 0xc1d90008.
 * No input. The live ring is the function 4 reply at put 0x1d8. The
 * host chooses the GPU offset. This does not ring token 0x59 and does
 * not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_VIRT 0x0022e160u
/* Function 14 maps handle 0xc1d3000b through 0xc1d90008 at
 * 0x1001c0000. No input. The live ring is the function 52 reply at
 * put 0x1e0. This does not ring token 0x59 and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_MAP 0x0022e164u
/* One host release on PFN 0x27fe35. No input. Methods sit at byte 0.
 * GPFIFO slot 26 must still read zero. Ring token 0x59 once after
 * the methods and the entry are queued. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_SEMA 0x0022e168u
/* Copy 16 bytes from GPU VA 0x100100000 to GPU VA 0x1001c0100
 * and ring token 0x59 once. No input. Methods start at byte 0x60.
 * GPFIFO slot 27 must still read zero. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_DMA 0x0022e16cu
/* Copy 64 bytes from GPU VA 0x100100000 to GPU VA 0x1001c0200
 * and ring token 0x59 once. No input. Methods start at byte 0x110.
 * GPFIFO slot 28 must still read zero. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_DMA64 0x0022e170u
/* Copy 256 bytes from GPU VA 0x100100000 to GPU VA 0x1001c0300
 * and ring token 0x59 once. No input. Methods start at byte 0x240.
 * GPFIFO slot 29 must still read zero. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_DMA256 0x0022e174u
/* Copy 1024 bytes from GPU VA 0x100100000 to GPU VA 0x1001c0500
 * and ring token 0x59 once. No input. Methods start at byte 0x400.
 * GPFIFO slot 30 must still read zero. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_DMA1024 0x0022e178u
/* Copy 512 bytes from GPU VA 0x1001c0500 to GPU VA 0x1001c0a00
 * and ring token 0x59 once. No input. Methods start at byte 0x900.
 * GPFIFO slot 31 must still read zero. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_SRC512 0x0022e17cu
/* Copy 256 bytes from GPU VA 0x1001c0a00 to GPU VA 0x1001c0d00
 * and ring token 0x59 once. No input. Methods start at byte 0xc00.
 * GPFIFO slot 32 must still read zero. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_SRC256 0x0022e180u
/* Copy 256 bytes from GPU VA 0x1001c0d00 to GPU VA 0x1001c0f00
 * and ring token 0x59 once. No input. Methods start at byte 0xe00.
 * GPFIFO slot 33 must still read zero. This does not post an RPC
 * and does not write token 0x58. The destination ends at byte 0xfff. */
#define OSVGPU_IOCTL_POST_CE_PUSH3_TAIL 0x0022e184u
/* Function 4 for one new system page, handle 0xc1d3000c. No input.
 * The live ring is the function 14 reply at put 0x1e8. PFN 0x27fe35
 * and every earlier taken PFN are rejected. This does not ring token
 * 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4 0x0022e188u
/* Function 52 for the fourth system page, virtual handle 0xc1d90009.
 * No input. The live ring is the function 4 reply at put 0x1f0. The
 * host chooses the GPU offset. This does not ring token 0x59 and does
 * not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_VIRT 0x0022e18cu
/* Function 14 maps handle 0xc1d3000c through 0xc1d90009 at
 * 0x100200000. No input. The live ring is the function 52 reply at
 * put 0x1f8. This does not ring token 0x59 and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_MAP 0x0022e190u
/* One host release on PFN 0x27fe34. No input. Methods sit at byte 0.
 * GPFIFO slot 34 must still read zero. Ring token 0x59 once after
 * the methods and the entry are queued. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_SEMA 0x0022e194u
/* Copy 16 bytes from GPU VA 0x100100000 to GPU VA 0x100200100
 * and ring token 0x59 once. No input. Methods start at byte 0x60
 * of PFN 0x27fe34. GPFIFO slot 35 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_DMA 0x0022e198u
/* Copy 64 bytes from GPU VA 0x100100000 to GPU VA 0x100200200
 * and ring token 0x59 once. No input. Methods start at byte 0x110
 * of PFN 0x27fe34. GPFIFO slot 36 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_DMA64 0x0022e19cu
/* Copy 256 bytes from GPU VA 0x100100000 to GPU VA 0x100200300
 * and ring token 0x59 once. No input. Methods start at byte 0x240
 * of PFN 0x27fe34. GPFIFO slot 37 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_DMA256 0x0022e1a0u
/* Copy 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100200500
 * and ring token 0x59 once. No input. Methods start at byte 0x400
 * of PFN 0x27fe34. GPFIFO slot 38 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_DMA1024 0x0022e1a4u
/* Read 512 bytes from GPU VA 0x100200500 to GPU VA 0x100200a00
 * and ring token 0x59 once. No input. Methods start at byte 0x900
 * of PFN 0x27fe34. GPFIFO slot 39 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_SRC512 0x0022e1a8u
/* Read 256 bytes from GPU VA 0x100200a00 to GPU VA 0x100200d00
 * and ring token 0x59 once. No input. Methods start at byte 0xc00
 * of PFN 0x27fe34. GPFIFO slot 40 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_SRC256 0x0022e1acu
/* Copy 256 bytes from GPU VA 0x100200d00 to GPU VA 0x100200f00
 * and ring token 0x59 once. No input. Methods start at byte 0xe00
 * of PFN 0x27fe34. GPFIFO slot 41 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH4_TAIL 0x0022e1b0u
/* Function 4 for one new system page, handle 0xc1d3000d. No input.
 * The live ring is the function 14 reply at put 0x200. PFN 0x27fe34,
 * PFN 0x27fe35, and every earlier taken PFN are rejected. This does
 * not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5 0x0022e1b4u
/* Function 52 for the fifth system page, virtual handle 0xc1d9000a.
 * No input. The live ring is the function 4 reply at put 0x208. The
 * host chooses the GPU offset. This does not ring token 0x59 and does
 * not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_VIRT 0x0022e1b8u
/* Function 14 maps handle 0xc1d3000d through 0xc1d9000a at
 * 0x100240000. No input. The live ring is the function 52 reply at
 * put 0x210. This does not ring token 0x59 and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_MAP 0x0022e1bcu
/* One host release on PFN 0x27fe33. No input. Methods sit at byte 0.
 * GPFIFO slot 42 must still read zero. Ring token 0x59 once after
 * the methods and the entry are queued. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_SEMA 0x0022e1c0u
/* Copy 16 bytes from GPU VA 0x100100000 to GPU VA 0x100240100
 * and ring token 0x59 once. No input. Methods start at byte 0x60
 * of PFN 0x27fe33. GPFIFO slot 43 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_DMA 0x0022e1c4u
/* Copy 64 bytes from GPU VA 0x100100000 to GPU VA 0x100240200
 * and ring token 0x59 once. No input. Methods start at byte 0x110
 * of PFN 0x27fe33. GPFIFO slot 44 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_DMA64 0x0022e1c8u
/* Copy 256 bytes from GPU VA 0x100100000 to GPU VA 0x100240300
 * and ring token 0x59 once. No input. Methods start at byte 0x240
 * of PFN 0x27fe33. GPFIFO slot 45 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_DMA256 0x0022e1ccu
/* Copy 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100240500
 * and ring token 0x59 once. No input. Methods start at byte 0x400
 * of PFN 0x27fe33. GPFIFO slot 46 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_DMA1024 0x0022e1d0u
/* Read 512 bytes from GPU VA 0x100240500 to GPU VA 0x100240a00
 * and ring token 0x59 once. No input. Methods start at byte 0x900
 * of PFN 0x27fe33. GPFIFO slot 47 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_SRC512 0x0022e1d4u
/* Read 256 bytes from GPU VA 0x100240a00 to GPU VA 0x100240d00
 * and ring token 0x59 once. No input. Methods start at byte 0xc00
 * of PFN 0x27fe33. GPFIFO slot 48 must still read zero. This does
 * not post an RPC and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_SRC256 0x0022e1d8u
/* Copy 256 bytes from GPU VA 0x100240d00 to GPU VA 0x100240f00
 * and ring token 0x59 once. No input. Methods start at byte 0xe00
 * of PFN 0x27fe33. GPFIFO slot 49 must still read zero. The
 * destination ends at byte 0xfff. This does not post an RPC and
 * does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH5_TAIL 0x0022e1dcu
/* Function 4 for one new system page, handle 0xc1d3000e. No input.
 * The live ring is the function 14 reply at put 0x218. PFN 0x27fe33,
 * PFN 0x27fe34, PFN 0x27fe35, and every earlier taken PFN are rejected.
 * This does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH6 0x0022e1e0u
/* Function 52 for the sixth system page, virtual handle 0xc1d9000b.
 * No input. The live ring is the function 4 reply at put 0x220. The
 * host chooses the GPU offset. This does not ring token 0x59 and does
 * not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_VIRT 0x0022e1e4u
/* Function 14 maps handle 0xc1d3000e through 0xc1d9000b at
 * 0x100380000. No input. The live ring is the function 52 reply at
 * put 0x228. This does not ring token 0x59 and does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_MAP 0x0022e1e8u
/* One host release on PFN 0x27fe32. No input. Methods sit at byte 0.
 * GPFIFO slot 50 must still read zero. Ring token 0x59 once after
 * the methods and the entry are queued. This does not post an RPC
 * and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_SEMA 0x0022e1ecu
/* Copy 16 bytes from GPU VA 0x100100000 to GPU VA 0x100380100 and
 * ring token 0x59 once. No input. Methods start at byte 0x60 of
 * PFN 0x27fe32. GPFIFO slot 51 must still read zero. This does not
 * post an RPC and does not write token 0x58. Put stays 0x230. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_DMA 0x0022e1f0u
/* Copy 64 bytes from GPU VA 0x100100000 to GPU VA 0x100380200 and
 * ring token 0x59 once. No input. Methods start at byte 0x110 of
 * PFN 0x27fe32. GPFIFO slot 52 must still read zero. This does not
 * post an RPC and does not write token 0x58. Put stays 0x230. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_DMA64 0x0022e1f4u
/* Copy 256 bytes from GPU VA 0x100100000 to GPU VA 0x100380300 and
 * ring token 0x59 once. No input. Methods start at byte 0x240 of
 * PFN 0x27fe32. GPFIFO slot 53 must still read zero. This does not
 * post an RPC and does not write token 0x58. Put stays 0x230. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_DMA256 0x0022e1f8u
/* Copy 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100380500
 * and ring token 0x59 once. No input. Methods start at byte 0x400
 * of PFN 0x27fe32. GPFIFO slot 54 must still read zero. This does
 * not post an RPC and does not write token 0x58. Put stays 0x230. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_DMA1024 0x0022e1fcu
/* Read 512 bytes from GPU VA 0x100380500 to GPU VA 0x100380a00
 * and ring token 0x59 once. No input. Methods start at byte 0x900
 * of PFN 0x27fe32. GPFIFO slot 55 must still read zero. This does
 * not post an RPC and does not write token 0x58. Put stays 0x230. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_SRC512 0x0022e200u
/* Read 256 bytes from GPU VA 0x100380a00 to GPU VA 0x100380d00
 * and ring token 0x59 once. No input. Methods start at byte 0xc00
 * of PFN 0x27fe32. GPFIFO slot 56 must still read zero. This does
 * not post an RPC and does not write token 0x58. Put stays 0x230. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_SRC256 0x0022e204u
/* Copy 256 bytes from GPU VA 0x100380d00 to GPU VA 0x100380f00
 * and ring token 0x59 once. No input. Methods start at byte 0xe00
 * of PFN 0x27fe32. The destination ends at byte 0xfff. GPFIFO slot
 * 57 must still read zero. This does not post an RPC and does not
 * write token 0x58. Put stays 0x230. */
#define OSVGPU_IOCTL_POST_CE_PUSH6_TAIL 0x0022e208u
/* Function 4 for one new system page, handle 0xc1d3000f. No input.
 * The live ring is the function 14 reply at put 0x230. Sequence 71
 * moves put 0x230 to 0x238. PFN 0x27fe32 and every earlier taken PFN
 * are rejected. This is a page allocation, not a finished GPU
 * command. It does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH7 0x0022e20cu
/* Function 52 for the seventh system page, virtual handle
 * 0xc1d9000c. No input. The live ring is the function 4 reply at
 * put 0x238. Sequence 72 moves put 0x238 to 0x240. The host chooses
 * the GPU offset. This is a VA reservation, not a finished GPU
 * command. It does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_VIRT 0x0022e210u
/* Function 14 maps handle 0xc1d3000f through 0xc1d9000c at
 * 0x1003c0000. No input. The live ring is the function 52 reply at
 * put 0x240. Sequence 73 moves put 0x240 to 0x248. This is a map,
 * not a finished GPU command. It does not ring token 0x59 and does
 * not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_MAP 0x0022e214u
/* One host release on PFN 0x27fe31. No input. Methods sit at byte 0.
 * GPFIFO slot 58 must still read zero. Ring token 0x59 once after
 * the methods and the entry are queued. This does not post an RPC
 * and does not write token 0x58. Put stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_SEMA 0x0022e218u
/* One 16-byte copy on PFN 0x27fe31. No input. Methods sit at byte
 * 0x60. The source is GPU VA 0x100100000. The destination is GPU VA
 * 0x1003c0100. GPFIFO slot 59 must still read zero. Ring token 0x59
 * once after the methods and the entry are queued. This does not
 * post an RPC and does not write token 0x58. Put stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_DMA 0x0022e21cu
/* One 64-byte copy on PFN 0x27fe31. No input. Methods sit at byte
 * 0x110. The source is GPU VA 0x100100000. The destination is GPU
 * VA 0x1003c0200. GPFIFO slot 60 must still read zero. Ring token
 * 0x59 once after the methods and the entry are queued. This does
 * not post an RPC and does not write token 0x58. Put stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_DMA64 0x0022e220u
/* One 256-byte copy on PFN 0x27fe31. No input. Methods sit at byte
 * 0x240. The source is GPU VA 0x100100000. The destination is GPU
 * VA 0x1003c0300. GPFIFO slot 61 must still read zero. Ring token
 * 0x59 once after the methods and the entry are queued. This does
 * not post an RPC and does not write token 0x58. Put stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_DMA256 0x0022e224u
/* One 1024-byte copy on PFN 0x27fe31. No input. Methods sit at
 * byte 0x400. The source is GPU VA 0x100100000. The destination
 * is GPU VA 0x1003c0500. GPFIFO slot 62 must still read zero.
 * Ring token 0x59 once after the methods and the entry are queued.
 * This does not post an RPC and does not write token 0x58. Put
 * stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_DMA1024 0x0022e228u
/* One 512-byte read on PFN 0x27fe31. No input. Methods sit at
 * byte 0x900. The source is GPU VA 0x1003c0500. The destination
 * is GPU VA 0x1003c0a00. GPFIFO slot 63 must still read zero.
 * Ring token 0x59 once after the methods and the entry are queued.
 * This does not post an RPC and does not write token 0x58. Put
 * stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_SRC512 0x0022e22cu
/* One 256-byte read on PFN 0x27fe31. No input. Methods sit at
 * byte 0xc00. The source is GPU VA 0x1003c0a00. The destination
 * is GPU VA 0x1003c0d00. GPFIFO slot 64 must still read zero.
 * Ring token 0x59 once after the methods and the entry are queued.
 * This does not post an RPC and does not write token 0x58. Put
 * stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_SRC256 0x0022e230u
/* One 256-byte tail copy on PFN 0x27fe31. No input. Methods sit
 * at byte 0xe00. The source is GPU VA 0x1003c0d00. The destination
 * is GPU VA 0x1003c0f00. GPFIFO slot 65 must still read zero.
 * Ring token 0x59 once after the methods and the entry are queued.
 * This does not post an RPC and does not write token 0x58. Put
 * stays 0x248. */
#define OSVGPU_IOCTL_POST_CE_PUSH7_TAIL 0x0022e234u
/* Function 4 for one new system page, handle 0xc1d30010. No input.
 * The live ring is the function 14 reply at put 0x248. Sequence 74
 * moves put 0x248 to 0x250. PFN 0x27fe31 and every earlier taken PFN
 * are rejected. This is a page allocation, not a finished GPU
 * command. It does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8 0x0022e238u
/* Function 52 for the eighth system page, virtual handle
 * 0xc1d9000d. No input. The live ring is the function 4 reply at
 * put 0x250. Sequence 75 moves put 0x250 to 0x258. The host chooses
 * the GPU offset. This is a VA reservation, not a finished GPU
 * command. It does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_VIRT 0x0022e23cu
/* Function 14 maps handle 0xc1d30010 through 0xc1d9000d at
 * 0x100400000. No input. The live ring is the function 52 reply at
 * put 0x258. Sequence 76 moves put 0x258 to 0x260. This is a map,
 * not a finished GPU command. It does not ring token 0x59 and does
 * not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_MAP 0x0022e240u
/* One host release on the eighth system page. No input. Methods sit
 * at byte 0 of PFN 0x27fc4d. The release writes 0x53515583 at byte
 * 0x40. GPFIFO slot 66 points at GPU VA 0x100400000. GPPut becomes
 * 67. Ring token 0x59 once. Put stays 0x260. This is a finished GPU
 * command when byte 0x40 reads 0x53515583. It does not write token
 * 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_SEMA 0x0022e244u
/* Copy 16 bytes from GPU VA 0x100100000 to GPU VA 0x100400100.
 * No input. Methods sit at byte 0x60 of PFN 0x27fc4d. The release
 * writes 0x53515584 at byte 0xe0. GPFIFO slot 67. GPPut becomes 68.
 * Ring token 0x59 once. Put stays 0x260. This is a finished GPU
 * command when byte 0x100 reads 0x53515541 and byte 0xe0 reads
 * 0x53515584. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_DMA 0x0022e248u
/* Copy 64 bytes from GPU VA 0x100100000 to GPU VA 0x100400200.
 * No input. Methods sit at byte 0x110 of PFN 0x27fc4d. The release
 * writes 0x53515585 at byte 0x180. GPFIFO slot 68. GPPut becomes 69.
 * Ring token 0x59 once. Put stays 0x260. This is a finished GPU
 * command when byte 0x200 reads 0x53515541 and byte 0x180 reads
 * 0x53515585. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_DMA64 0x0022e24cu

/* Copy 256 bytes from GPU VA 0x100100000 to GPU VA 0x100400300.
 * No input. Methods sit at byte 0x240 of PFN 0x27fc4d. The release
 * writes 0x53515586 at byte 0x2c0. GPFIFO slot 69. GPPut becomes 70.
 * Ring token 0x59 once. Put stays 0x260. This is a finished GPU
 * command when byte 0x300 reads 0x53515541 and byte 0x2c0 reads
 * 0x53515586. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_DMA256 0x0022e250u

/* Copy 1024 bytes from GPU VA 0x100100000 to GPU VA 0x100400500.
 * No input. Methods sit at byte 0x400 of PFN 0x27fc4d. The release
 * writes 0x53515587 at byte 0x480. GPFIFO slot 70. GPPut becomes 71.
 * Ring token 0x59 once. Put stays 0x260. This is a finished GPU
 * command when byte 0x500 reads 0x53515541 and byte 0x480 reads
 * 0x53515587. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_DMA1024 0x0022e254u

/* Read 512 bytes from GPU VA 0x100400500 to GPU VA 0x100400a00.
 * No input. Methods sit at byte 0x900 of PFN 0x27fc4d. The release
 * writes 0x53515588 at byte 0x980. GPFIFO slot 71. GPPut becomes 72.
 * Ring token 0x59 once. Put stays 0x260. This is a finished GPU
 * command when byte 0xa00 reads 0x53515541 and byte 0x980 reads
 * 0x53515588. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_SRC512 0x0022e258u

/* Read 256 bytes from GPU VA 0x100400a00 to GPU VA 0x100400d00.
 * No input. Methods sit at byte 0xc00 of PFN 0x27fc4d. The release
 * writes 0x53515589 at byte 0xc80. GPFIFO slot 72. GPPut becomes 73.
 * Ring token 0x59 once. Put stays 0x260. This is a finished GPU
 * command when byte 0xd00 reads 0x53515541 and byte 0xc80 reads
 * 0x53515589. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_SRC256 0x0022e25cu

/* Copy 256 bytes from GPU VA 0x100400d00 to GPU VA 0x100400f00.
 * No input. Methods sit at byte 0xe00 of PFN 0x27fc4d. The release
 * writes 0x5351558a at byte 0xe80. GPFIFO slot 73. GPPut becomes 74.
 * Ring token 0x59 once. Put stays 0x260. page300 stays 0. This is a
 * finished GPU command when byte 0xf00 reads 0x53515541 and byte
 * 0xe80 reads 0x5351558a. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH8_TAIL 0x0022e260u

/* Function 4 for one new system page, handle 0xc1d30011. No input.
 * The live ring is the function 14 reply at put 0x260. Sequence 77
 * moves put 0x260 to 0x268. PFN 0x27fc4d and every earlier taken PFN
 * are rejected. This is a page allocation, not a finished GPU
 * command. It does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9 0x0022e264u

/* Function 52 for PFN 0x27fc44, handle 0xc1d9000e. No input.
 * The live ring is the function 4 reply at put 0x268. Sequence 78
 * moves put 0x268 to 0x270. The host chooses the GPU offset.
 * This is a VA reservation, not a finished GPU command. It does not
 * ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_VIRT 0x0022e268u

/* Function 14 maps handle 0xc1d30011 through 0xc1d9000e at
 * 0x100440000. No input. The live ring is the function 52 reply at
 * put 0x270. Sequence 79 moves put 0x270 to 0x278. PFN 0x27fc44
 * stays zero. This is a map, not a finished GPU command. It does
 * not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_MAP 0x0022e26cu

/* One host release on PFN 0x27fc44. No input. Methods sit at byte 0.
 * The release writes 0x5351558b at byte 0x40. GPFIFO slot 74. GPPut
 * becomes 75. Ring token 0x59 once. Put stays 0x278. This is a
 * finished GPU command when byte 0x40 reads 0x5351558b. It does not
 * write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_SEMA 0x0022e270u

/* One 16-byte copy on PFN 0x27fc44. No input. Methods sit at byte
 * 0x60. The copy reads 16 bytes from 0x100100000 and writes them at
 * 0x100440100. The release writes 0x5351558c at byte 0xe0. GPFIFO
 * slot 75. GPPut becomes 76. Ring token 0x59 once. Put stays 0x278.
 * This is a finished GPU command when those destination bytes match
 * the source and GPPut is 76. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_DMA 0x0022e274u

/* One 64-byte copy on PFN 0x27fc44. No input. Methods sit at byte
 * 0x110. The copy reads 64 bytes from 0x100100000 and writes them at
 * 0x100440200. The release writes 0x5351558d at byte 0x180. GPFIFO
 * slot 76. GPPut becomes 77. Ring token 0x59 once. Put stays 0x278.
 * This is a finished GPU command when those destination bytes match
 * the source and GPPut is 77. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_DMA64 0x0022e278u

/* One 256-byte copy on PFN 0x27fc44. No input. Methods sit at byte
 * 0x240. The copy reads 256 bytes from 0x100100000 and writes them
 * at 0x100440300. The release writes 0x5351558e at byte 0x2c0.
 * GPFIFO slot 77. GPPut becomes 78. Ring token 0x59 once. Put stays
 * 0x278. This is a finished GPU command when those destination bytes
 * match the source and GPPut is 78. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_DMA256 0x0022e27cu

/* One 1024-byte copy on PFN 0x27fc44. No input. Methods sit at byte
 * 0x400. The copy reads 1024 bytes from 0x100100000 and writes them
 * at 0x100440500. The release writes 0x5351558f at byte 0x480.
 * GPFIFO slot 78. GPPut becomes 79. Ring token 0x59 once. Put stays
 * 0x278. This is a finished GPU command when those destination bytes
 * match the source and GPPut is 79. It does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_DMA1024 0x0022e280u

/* One 512-byte read on PFN 0x27fc44. No input. Methods sit at byte
 * 0x900. The copy reads 512 bytes from 0x100440500 and writes them
 * at 0x100440a00. The release writes 0x53515590 at byte 0x980.
 * GPFIFO slot 79. GPPut becomes 80. Ring token 0x59 once. Put stays
 * 0x278. This is a finished GPU command when those destination bytes
 * match the 1024-byte source and GPPut is 80. It does not write
 * token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_SRC512 0x0022e284u

/* One 256-byte read on PFN 0x27fc44. No input. Methods sit at byte
 * 0xc00. The copy reads 256 bytes from 0x100440a00 and writes them
 * at 0x100440d00. The release writes 0x53515591 at byte 0xc80.
 * GPFIFO slot 80. GPPut becomes 81. Ring token 0x59 once. Put stays
 * 0x278. This is a finished GPU command when those destination bytes
 * match the 512-byte source and GPPut is 81. It does not write
 * token 0x58. page300 stays 0. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_SRC256 0x0022e288u

/* One 256-byte tail on PFN 0x27fc44. No input. Methods sit at byte
 * 0xe00. The copy reads 256 bytes from 0x100440d00 and writes them
 * at 0x100440f00. The release writes 0x53515592 at byte 0xe80.
 * GPFIFO slot 81. GPPut becomes 82. Ring token 0x59 once. Put stays
 * 0x278. This is a finished GPU command when those destination bytes
 * match the 256-byte source and GPPut is 82. It does not write
 * token 0x58. page300 stays 0. */
#define OSVGPU_IOCTL_POST_CE_PUSH9_TAIL 0x0022e28cu

/* Function 4 for one new system page, handle 0xc1d30012. No input.
 * The live ring is the function 14 reply at put 0x278. Sequence 80
 * moves put 0x278 to 0x280. PFN 0x27fc44 and every earlier taken PFN
 * are rejected. This is a page allocation, not a finished GPU
 * command. It does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH10 0x0022e290u

/* Function 52 for PFN 0x27fc43, handle 0xc1d9000f. No input.
 * The live ring is the function 4 reply at put 0x280. Sequence 81
 * moves put 0x280 to 0x288. The host chooses the GPU offset.
 * PFN 0x27fc43 stays zero. This is a VA reservation, not a finished
 * GPU command. It does not ring token 0x59 and does not write
 * token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_VIRT 0x0022e294u

/* Function 14 maps handle 0xc1d30012 through 0xc1d9000f at
 * 0x100480000. No input. The live ring is the function 52 reply at
 * put 0x288. Sequence 82 moves put 0x288 to 0x290. PFN 0x27fc43
 * stays zero. This is a map, not a finished GPU command. It does
 * not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_MAP 0x0022e298u

/* One host release on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. Methods sit at byte 0
 * of PFN 0x27fc43. The release writes 0x53515593 at byte 0x40.
 * GPFIFO slot 82 is bytes 656 and 660. GPPut becomes 83. Token
 * 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_SEMA 0x0022e29cu

/* One 16-byte copy on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. GPPut is 83. Methods
 * sit at byte 0x60 of PFN 0x27fc43. Sixteen bytes move from
 * 0x100100000 to 0x100480100. The release writes 0x53515594 at
 * byte 0xe0. GPFIFO slot 83 is bytes 664 and 668. GPPut becomes
 * 84. Token 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_DMA 0x0022e2a0u

/* One 64-byte copy on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. GPPut is 84. Methods
 * sit at byte 0x110 of PFN 0x27fc43. Sixty-four bytes move from
 * 0x100100000 to 0x100480200. The release writes 0x53515595 at
 * byte 0x180. GPFIFO slot 84 is bytes 672 and 676. GPPut becomes
 * 85. Token 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_DMA64 0x0022e2a4u

/* One 256-byte copy on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. GPPut is 85. Methods
 * sit at byte 0x240 of PFN 0x27fc43. 256 bytes move from
 * 0x100100000 to 0x100480300. The release writes 0x53515596 at
 * byte 0x2c0. GPFIFO slot 85 is bytes 680 and 684. GPPut becomes
 * 86. Token 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_DMA256 0x0022e2a8u

/* One 1024-byte copy on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. GPPut is 86. Methods
 * sit at byte 0x400 of PFN 0x27fc43. 1024 bytes move from
 * 0x100100000 to 0x100480500. The release writes 0x53515597 at
 * byte 0x480. GPFIFO slot 86 is bytes 688 and 692. GPPut becomes
 * 87. Token 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_DMA1024 0x0022e2acu

/* One 512-byte read on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. GPPut is 87. Methods
 * sit at byte 0x900 of PFN 0x27fc43. 512 bytes move from
 * 0x100480500 to 0x100480a00. The release writes 0x53515598 at
 * byte 0x980. GPFIFO slot 87 is bytes 696 and 700. GPPut becomes
 * 88. Token 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_SRC512 0x0022e2b0u

/* One 256-byte read on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. GPPut is 88. Methods
 * sit at byte 0xc00 of PFN 0x27fc43. 256 bytes move from
 * 0x100480a00 to 0x100480d00. The release writes 0x53515599 at
 * byte 0xc80. GPFIFO slot 88 is bytes 704 and 708. GPPut becomes
 * 89. Token 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_SRC256 0x0022e2b4u

/* One 256-byte tail on the tenth system page. No input. The live
 * ring is the function 14 reply at put 0x290. GPPut is 89. Methods
 * sit at byte 0xe00 of PFN 0x27fc43. 256 bytes move from
 * 0x100480d00 to 0x100480f00. The release writes 0x5351559a at
 * byte 0xe80. GPFIFO slot 89 is bytes 712 and 716. GPPut becomes
 * 90. Token 0x59 is written once. Send put stays 0x290. */
#define OSVGPU_IOCTL_POST_CE_PUSH10_TAIL 0x0022e2b8u

/* Function 4 for one new system page, handle 0xc1d30013. No input.
 * The live ring is the function 14 reply at put 0x290. Sequence 83
 * moves put 0x290 to 0x298. PFN 0x27fc43 and every earlier taken PFN
 * are rejected. This is a page allocation, not a finished GPU
 * command. It does not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH11 0x0022e2bcu

/* Function 52 for PFN 0x27fc42, handle 0xc1d90010. No input.
 * The live ring is the function 4 reply at put 0x298. Sequence 84
 * moves put 0x298 to 0x2a0. The host chooses the GPU offset.
 * PFN 0x27fc42 stays zero. This is a VA reservation, not a finished
 * GPU command. It does not ring token 0x59 and does not write
 * token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_VIRT 0x0022e2c0u

/* Function 14 maps handle 0xc1d30013 through 0xc1d90010 at
 * 0x1004c0000. No input. The live ring is the function 52 reply at
 * put 0x2a0. Sequence 85 moves put 0x2a0 to 0x2a8. PFN 0x27fc42
 * stays zero. This is a map, not a finished GPU command. It does
 * not ring token 0x59 and does not write token 0x58. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_MAP 0x0022e2c4u

/* One host release on the eleventh system page. No input. The live
 * ring is the function 14 reply at put 0x2a8. Methods sit at byte 0
 * of PFN 0x27fc42. The release writes 0x5351559b at byte 0x40.
 * GPFIFO slot 90 is bytes 720 and 724. GPPut becomes 91. Token
 * 0x59 is written once. Send put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_SEMA 0x0022e2c8u

/* One 16-byte COPY0 on the eleventh system page. No input. The live
 * ring is the host release at GPPut 91. Methods sit at byte 0x60 of
 * PFN 0x27fc42. Sixteen bytes move from 0x100100000 to 0x1004c0100.
 * The release writes 0x5351559c at byte 0xe0. GPFIFO slot 91 is
 * bytes 728 and 732. GPPut becomes 92. Token 0x59 is written once.
 * Send put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_DMA 0x0022e2ccu

/* One 64-byte COPY0 on the eleventh system page. No input. The live
 * ring is the 16-byte copy at GPPut 92. Methods sit at byte 0x110 of
 * PFN 0x27fc42. Sixty-four bytes move from 0x100100000 to
 * 0x1004c0200. The release writes 0x5351559d at byte 0x180. GPFIFO
 * slot 92 is bytes 736 and 740. GPPut becomes 93. Token 0x59 is
 * written once. Send put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_DMA64 0x0022e2d0u

/* One 256-byte COPY0 on the eleventh system page. No input. The live
 * ring is the 64-byte copy at GPPut 93. Methods sit at byte 0x240 of
 * PFN 0x27fc42. 256 bytes move from 0x100100000 to 0x1004c0300. The
 * release writes 0x5351559e at byte 0x2c0. GPFIFO slot 93 is bytes
 * 744 and 748. GPPut becomes 94. Token 0x59 is written once. Send
 * put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_DMA256 0x0022e2d4u

/* One 1024-byte COPY0 on the eleventh system page. No input. The
 * live ring is the 256-byte copy at GPPut 94. Methods sit at byte
 * 0x400 of PFN 0x27fc42. 1024 bytes move from 0x100100000 to
 * 0x1004c0500. The release writes 0x5351559f at byte 0x480. GPFIFO
 * slot 94 is bytes 752 and 756. GPPut becomes 95. Token 0x59 is
 * written once. Send put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_DMA1024 0x0022e2d8u

/* One 512-byte read on the eleventh system page. No input. The live
 * ring is the 1024-byte copy at GPPut 95. Methods sit at byte 0x900
 * of PFN 0x27fc42. 512 bytes move from 0x1004c0500 to 0x1004c0a00.
 * The release writes 0x535155a0 at byte 0x980. GPFIFO slot 95 is
 * bytes 760 and 764. GPPut becomes 96. Token 0x59 is written once.
 * Send put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_SRC512 0x0022e2dcu

/* One 256-byte read on the eleventh system page. No input. The live
 * ring is the 512-byte read at GPPut 96. Methods sit at byte 0xc00
 * of PFN 0x27fc42. 256 bytes move from 0x1004c0a00 to 0x1004c0d00.
 * The release writes 0x535155a1 at byte 0xc80. GPFIFO slot 96 is
 * bytes 768 and 772. GPPut becomes 97. Token 0x59 is written once.
 * Send put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_SRC256 0x0022e2e0u

/* One 256-byte tail on the eleventh system page. No input. The live
 * ring is the 256-byte read at GPPut 97. Methods sit at byte 0xe00
 * of PFN 0x27fc42. 256 bytes move from 0x1004c0d00 to 0x1004c0f00.
 * The release writes 0x535155a2 at byte 0xe80. GPFIFO slot 97 is
 * bytes 776 and 780. GPPut becomes 98. Token 0x59 is written once.
 * Send put stays 0x2a8. */
#define OSVGPU_IOCTL_POST_CE_PUSH11_TAIL 0x0022e2e4u

/* One function 4 for a twelfth system page. No input. The live ring
 * is the function 14 reply at put 0x2a8. Handle 0xc1d30014.
 * Sequence 86. Put moves 0x2a8 -> 0x2b0. Rejects 0x27fc42,
 * 0x27fc43, 0x27fc44, and 0x27fc4d. Does not ring token 0x59 and
 * does not write a GPFIFO slot. This is a page allocation, not a
 * finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH12 0x0022e2e8u

/* One function 52 for the twelfth system page. No input. The live
 * ring is the function 4 reply at put 0x2b0. Handle 0xc1d90011.
 * PFN 0x27fc41 is the empty page. Sequence 87. Put moves
 * 0x2b0 -> 0x2b8. The host chooses the GPU offset. Does not ring
 * token 0x59 and does not write a GPFIFO slot. This is a VA
 * reservation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_VIRT 0x0022e2ecu

/* One function 14 for the twelfth system page. No input. The live
 * ring is the function 52 reply at put 0x2b8. Maps 0xc1d30014
 * through 0xc1d90011 at 0x100500000. Sequence 88. Put moves
 * 0x2b8 -> 0x2c0. PFN 0x27fc41 stays zero. Does not ring token
 * 0x59 and does not write a GPFIFO slot. This is a map, not a
 * finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_MAP 0x0022e2f0u

/* One host release on the twelfth system page. No input. The live
 * ring is the function 14 reply at put 0x2c0. Methods sit at byte 0
 * of PFN 0x27fc41. The release writes 0x535155a3 at byte 0x40.
 * GPFIFO slot 98 is bytes 784 and 788. GPPut becomes 99. Token
 * 0x59 is written once. Send put stays 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_SEMA 0x0022e2f4u

/* Copy 16 bytes from 0x100100000 to byte 0x100 of PFN 0x27fc41.
 * No input. Methods sit at byte 0x60. The release writes 0x535155a4
 * at byte 0xe0. GPFIFO slot 99 is bytes 792 and 796. GPPut becomes
 * 100. Token 0x59 is written once. Send put stays 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_DMA 0x0022e2f8u

/* Copy 64 bytes from 0x100100000 to byte 0x200 of PFN 0x27fc41.
 * No input. Methods sit at byte 0x110. The release writes
 * 0x535155a5 at byte 0x180. GPFIFO slot 100 is bytes 800 and 804.
 * GPPut becomes 101. Token 0x59 is written once. Send put stays
 * 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_DMA64 0x0022e2fcu

/* Copy 256 bytes from 0x100100000 to byte 0x300 of PFN 0x27fc41.
 * No input. Methods sit at byte 0x240. The release writes
 * 0x535155a6 at byte 0x2c0. GPFIFO slot 101 is bytes 808 and 812.
 * GPPut becomes 102. Token 0x59 is written once. Send put stays
 * 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_DMA256 0x0022e300u

/* Copy 1024 bytes from 0x100100000 to byte 0x500 of PFN 0x27fc41.
 * No input. Methods sit at byte 0x400. The release writes
 * 0x535155a7 at byte 0x480. GPFIFO slot 102 is bytes 816 and 820.
 * GPPut becomes 103. Token 0x59 is written once. Send put stays
 * 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_DMA1024 0x0022e304u

/* Read 512 bytes from byte 0x500 of PFN 0x27fc41 to byte 0xa00.
 * No input. Methods sit at byte 0x900. The release writes
 * 0x535155a8 at byte 0x980. GPFIFO slot 103 is bytes 824 and 828.
 * GPPut becomes 104. Token 0x59 is written once. Send put stays
 * 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_SRC512 0x0022e308u

/* Read 256 bytes from byte 0xa00 of PFN 0x27fc41 to byte 0xd00.
 * No input. Methods sit at byte 0xc00. The release writes
 * 0x535155a9 at byte 0xc80. GPFIFO slot 104 is bytes 832 and 836.
 * GPPut becomes 105. Token 0x59 is written once. Send put stays
 * 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_SRC256 0x0022e30cu

/* Read 256 bytes from byte 0xd00 of PFN 0x27fc41 to byte 0xf00.
 * No input. Methods sit at byte 0xe00. The release writes
 * 0x535155aa at byte 0xe80. GPFIFO slot 105 is bytes 840 and 844.
 * GPPut becomes 106. Token 0x59 is written once. Send put stays
 * 0x2c0. */
#define OSVGPU_IOCTL_POST_CE_PUSH12_TAIL 0x0022e310u

/* One function 4 for a thirteenth system page. No input. The live
 * ring is the function 14 reply at put 0x2c0. Handle 0xc1d30015.
 * Sequence 89. Put moves 0x2c0 -> 0x2c8. Rejects 0x27fc41,
 * 0x27fc42, 0x27fc43, 0x27fc44, and 0x27fc4d. Does not ring token
 * 0x59 and does not write a GPFIFO slot. This is a page allocation,
 * not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH13 0x0022e314u

/* One function 52 for the thirteenth system page. No input. The live
 * ring is the function 4 reply at put 0x2c8. Handle 0xc1d90012.
 * PFN 0x27fc40 is the empty page. Sequence 90. Put moves
 * 0x2c8 -> 0x2d0. The host chooses the GPU offset. Does not ring
 * token 0x59 and does not write a GPFIFO slot. This is a VA
 * reservation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_VIRT 0x0022e318u

/* One function 14 for the thirteenth system page. No input. The live
 * ring is the function 52 reply at put 0x2d0. Maps 0xc1d30015 through
 * 0xc1d90012 at 0x100540000. Sequence 91. Put moves 0x2d0 -> 0x2d8.
 * PFN 0x27fc40 stays zero. Does not ring token 0x59 and does not
 * write a GPFIFO slot. This is a map, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_MAP 0x0022e31cu

/* One host release on PFN 0x27fc40. No input. The live ring is the
 * function 14 reply at put 0x2d8. Methods sit at byte 0. The release
 * writes 0x535155ab at byte 0x40. GPFIFO slot 106 is bytes 848 and
 * 852. GPPut becomes 107. Token 0x59 is written once. Send put stays
 * 0x2d8. This is a finished GPU command when byte 0x40 is 0x535155ab
 * and GPPut is 107. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_SEMA 0x0022e320u

/* Copy 16 bytes from 0x100100000 to byte 0x100 of PFN 0x27fc40.
 * No input. Methods sit at byte 0x60. The release writes 0x535155ac
 * at byte 0xe0. GPFIFO slot 107 is bytes 856 and 860. GPPut becomes
 * 108. Token 0x59 is written once. Send put stays 0x2d8. This is a
 * finished GPU command when byte 0x100 is 0x53515541, byte 0xe0 is
 * 0x535155ac, and GPPut is 108. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_DMA 0x0022e324u

/* Copy 64 bytes from 0x100100000 to byte 0x200 of PFN 0x27fc40.
 * No input. Methods sit at byte 0x110. The release writes 0x535155ad
 * at byte 0x180. GPFIFO slot 108 is bytes 864 and 868. GPPut becomes
 * 109. Token 0x59 is written once. Send put stays 0x2d8. This is a
 * finished GPU command when byte 0x200 is 0x53515541, byte 0x180 is
 * 0x535155ad, and GPPut is 109. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_DMA64 0x0022e328u

/* Copy 256 bytes from 0x100100000 to byte 0x300 of PFN 0x27fc40.
 * No input. Methods sit at byte 0x240. The release writes 0x535155ae
 * at byte 0x2c0. GPFIFO slot 109 is bytes 872 and 876. GPPut becomes
 * 110. Token 0x59 is written once. Send put stays 0x2d8. This is a
 * finished GPU command when byte 0x300 is 0x53515541, byte 0x2c0 is
 * 0x535155ae, and GPPut is 110. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_DMA256 0x0022e32cu

/* Copy 1024 bytes from 0x100100000 to byte 0x500 of PFN 0x27fc40.
 * No input. Methods sit at byte 0x400. The release writes 0x535155af
 * at byte 0x480. GPFIFO slot 110 is bytes 880 and 884. GPPut becomes
 * 111. Token 0x59 is written once. Send put stays 0x2d8. This is a
 * finished GPU command when byte 0x500 is 0x53515541, byte 0x480 is
 * 0x535155af, and GPPut is 111. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_DMA1024 0x0022e330u

/* Read 512 bytes from byte 0x500 of PFN 0x27fc40 to byte 0xa00.
 * No input. Methods sit at byte 0x900. The release writes 0x535155b0
 * at byte 0x980. GPFIFO slot 111 is bytes 888 and 892. GPPut becomes
 * 112. Token 0x59 is written once. Send put stays 0x2d8. This is a
 * finished GPU command when byte 0xa00 is 0x53515541, byte 0x980 is
 * 0x535155b0, and GPPut is 112. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_SRC512 0x0022e334u

/* Read 256 bytes from byte 0xa00 of PFN 0x27fc40 to byte 0xd00.
 * No input. Methods sit at byte 0xc00. The release writes 0x535155b1
 * at byte 0xc80. GPFIFO slot 112 is bytes 896 and 900. GPPut becomes
 * 113. Token 0x59 is written once. Send put stays 0x2d8. Printed
 * page300 stays 0. This is a finished GPU command when byte 0xd00 is
 * 0x53515541, byte 0xc80 is 0x535155b1, and GPPut is 113. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_SRC256 0x0022e338u

/* Read 256 bytes from byte 0xd00 of PFN 0x27fc40 to byte 0xf00.
 * No input. Methods sit at byte 0xe00. The release writes 0x535155b2
 * at byte 0xe80. GPFIFO slot 113 is bytes 904 and 908. GPPut becomes
 * 114. Token 0x59 is written once. Send put stays 0x2d8. Printed
 * page300 stays 0. This is a finished GPU command when byte 0xf00 is
 * 0x53515541, byte 0xe80 is 0x535155b2, and GPPut is 114. */
#define OSVGPU_IOCTL_POST_CE_PUSH13_TAIL 0x0022e33cu

/* One function 4 for a fourteenth system page. No input. The live
 * ring is the function 14 reply at put 0x2d8. Handle 0xc1d30016.
 * Sequence 92. Put moves 0x2d8 -> 0x2e0. Rejects 0x27fc40 and
 * 0x27fc41. Does not ring token 0x59 and does not write a GPFIFO
 * slot. GPPut stays 114. Slot 114 stays zero. This is a page
 * allocation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH14 0x0022e340u

/* One function 52 for PFN 0x27fc3f. No input. The live ring is
 * the function 4 reply at put 0x2e0. Handle 0xc1d90013.
 * Sequence 93. Put moves 0x2e0 -> 0x2e8. The host chooses the
 * GPU offset. PFN 0x27fc3f stays zero. Does not ring token
 * 0x59 and does not write a GPFIFO slot. GPPut stays 114.
 * This is a VA reservation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_VIRT 0x0022e344u

/* One function 14 for PFN 0x27fc3f at 0x100580000. No input.
 * The live ring is the function 52 reply at put 0x2e8.
 * Virtual object 0xc1d90013. Memory handle 0xc1d30016.
 * Sequence 94. Put moves 0x2e8 -> 0x2f0. The page stays
 * zero. Does not ring token 0x59 and does not write a
 * GPFIFO slot. GPPut stays 114. This is a map, not a
 * finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_MAP 0x0022e348u

/* One host release on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0. The release writes 0x535155b3 at byte 0x40. GPFIFO slot
 * 114. GPPut becomes 115. Token 0x59 is written once. Send
 * put stays 0x2f0. This is a finished GPU command when byte
 * 0x40 is 0x535155b3 and GPPut is 115. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_SEMA 0x0022e34cu

/* One 16-byte copy on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0x60. The release writes 0x535155b4 at byte 0xe0. GPFIFO
 * slot 115. GPPut becomes 116. Token 0x59 is written once.
 * Send put stays 0x2f0. This is a finished GPU command when
 * byte 0x100 is 0x53515541, byte 0xe0 is 0x535155b4, and
 * GPPut is 116. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_DMA 0x0022e350u

/* One 64-byte copy on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0x110. The release writes 0x535155b5 at byte 0x180. GPFIFO
 * slot 116. GPPut becomes 117. Token 0x59 is written once.
 * Send put stays 0x2f0. This is a finished GPU command when
 * byte 0x200 is 0x53515541, byte 0x180 is 0x535155b5, and
 * GPPut is 117. page_300 is dest+32. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_DMA64 0x0022e354u

/* One 256-byte copy on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0x240. The release writes 0x535155b6 at byte 0x2c0. GPFIFO
 * slot 117. GPPut becomes 118. Token 0x59 is written once.
 * Send put stays 0x2f0. This is a finished GPU command when
 * byte 0x300 is 0x53515541, byte 0x2c0 is 0x535155b6, and
 * GPPut is 118. page_300 is dest+128. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_DMA256 0x0022e358u

/* One 1024-byte copy on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0x400. The release writes 0x535155b7 at byte 0x480. GPFIFO
 * slot 118. GPPut becomes 119. Token 0x59 is written once.
 * Send put stays 0x2f0. This is a finished GPU command when
 * byte 0x500 is 0x53515541, byte 0x480 is 0x535155b7, and
 * GPPut is 119. page_300 is dest+256. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_DMA1024 0x0022e35cu

/* One 512-byte read on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0x900. The release writes 0x535155b8 at byte 0x980. GPFIFO
 * slot 119. GPPut becomes 120. Token 0x59 is written once.
 * Send put stays 0x2f0. This is a finished GPU command when
 * byte 0xa00 is 0x53515541, byte 0x980 is 0x535155b8, and
 * GPPut is 120. page_300 is dest+256. The pre-store page_300
 * is source+256. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_SRC512 0x0022e360u

/* One 256-byte read on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0xc00. The release writes 0x535155b9 at byte 0xc80. GPFIFO
 * slot 120. GPPut becomes 121. Token 0x59 is written once.
 * Send put stays 0x2f0. page_300 stays 0, and that 0 is
 * success. This is a finished GPU command when byte 0xd00
 * is 0x53515541, byte 0xc80 is 0x535155b9, and GPPut is 121. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_SRC256 0x0022e364u

/* One 256-byte tail on PFN 0x27fc3f. No input. The live ring
 * is the function 14 reply at put 0x2f0. Methods sit at byte
 * 0xe00. The release writes 0x535155ba at byte 0xe80. GPFIFO
 * slot 121. GPPut becomes 122. Token 0x59 is written once.
 * Send put stays 0x2f0. page_300 stays 0, and that 0 is
 * success. This is a finished GPU command when byte 0xf00
 * is 0x53515541, byte 0xe80 is 0x535155ba, and GPPut is 122. */
#define OSVGPU_IOCTL_POST_CE_PUSH14_TAIL 0x0022e368u

/* One function 4 for a fifteenth system page. No input. The live
 * ring is the function 14 reply at put 0x2f0. Handle 0xc1d30017.
 * Sequence 95. Put moves 0x2f0 -> 0x2f8. Rejects 0x27fc3f,
 * 0x27fc40, and 0x27fc41. Does not ring token 0x59 and does not
 * write a GPFIFO slot. GPPut stays 122. Slot 122 stays zero.
 * This is a page allocation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH15 0x0022e36cu

/* One function 52 for PFN 0x27fc3e. No input. The live ring is
 * the function 4 reply at put 0x2f8. Handle 0xc1d90014.
 * Sequence 96. Put moves 0x2f8 -> 0x300. The host chooses the
 * GPU offset. PFN 0x27fc3e stays zero. Does not ring token
 * 0x59 and does not write a GPFIFO slot. GPPut stays 122.
 * Slot 122 stays zero. This is a VA reservation, not a
 * finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_VIRT 0x0022e370u

/* One function 14 for PFN 0x27fc3e. No input. The live ring is
 * the function 52 reply at put 0x300. Maps handle 0xc1d30017
 * through virtual object 0xc1d90014 at 0x1005c0000.
 * Sequence 97. Put moves 0x300 -> 0x308. PFN 0x27fc3e stays
 * zero. Does not ring token 0x59 and does not write a GPFIFO
 * slot. GPPut stays 122. Slot 122 stays zero. This is a DMA
 * map, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_MAP 0x0022e374u

/* One host release on PFN 0x27fc3e. No input. The live ring is
 * the function 14 reply at put 0x308. Methods sit at byte 0.
 * The release writes 0x535155bb at byte 0x40. GPFIFO slot 122.
 * GPPut becomes 123. Token 0x59 is written once. Send put stays
 * 0x308. This is a finished GPU command when byte 0x40 is
 * 0x535155bb and GPPut is 123. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_SEMA 0x0022e378u

/* Copy 16 bytes from 0x100100000 to byte 0x100 of PFN 0x27fc3e.
 * No input. Methods sit at byte 0x60. The release writes
 * 0x535155bc at byte 0xe0. GPFIFO slot 123. GPPut becomes 124.
 * Token 0x59 is written once. Send put stays 0x308. Byte 0 and
 * byte 0x40 stay the host release. This is a finished GPU
 * command when byte 0x100 is 0x53515541, byte 0xe0 is
 * 0x535155bc, and GPPut is 124. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_DMA 0x0022e37cu

/* Copy 64 bytes from 0x100100000 to byte 0x200 of PFN 0x27fc3e.
 * No input. Methods sit at byte 0x110. The release writes
 * 0x535155bd at byte 0x180. GPFIFO slot 124. GPPut becomes 125.
 * Token 0x59 is written once. Send put stays 0x308. Byte 0,
 * byte 0x40, byte 0x60, byte 0x100, and byte 0xe0 stay. This
 * is a finished GPU command when byte 0x200 is 0x53515541,
 * byte 0x180 is 0x535155bd, and GPPut is 125. page300 is
 * dest+32, and 0x53515541 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_DMA64 0x0022e380u

/* Copy 256 bytes from 0x100100000 to byte 0x300 of PFN 0x27fc3e.
 * No input. Methods sit at byte 0x240. The release writes
 * 0x535155be at byte 0x2c0. GPFIFO slot 125. GPPut becomes 126.
 * Token 0x59 is written once. Send put stays 0x308. Byte 0,
 * byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte 0x110,
 * byte 0x180, and byte 0x200 stay. This is a finished GPU
 * command when byte 0x300 is 0x53515541, byte 0x2c0 is
 * 0x535155be, and GPPut is 126. page300 is dest+128, and
 * 0x53515541 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_DMA256 0x0022e384u

/* Copy 1024 bytes from 0x100100000 to byte 0x500 of PFN 0x27fc3e.
 * No input. Methods sit at byte 0x400. The release writes
 * 0x535155bf at byte 0x480. GPFIFO slot 126. GPPut becomes 127.
 * Token 0x59 is written once. Send put stays 0x308. Byte 0,
 * byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte 0x110,
 * byte 0x180, byte 0x200, byte 0x240, byte 0x2c0, and byte
 * 0x300 stay. This is a finished GPU command when byte 0x500
 * is 0x53515541, byte 0x480 is 0x535155bf, and GPPut is 127.
 * page300 is dest+256, and 0x53515541 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_DMA1024 0x0022e388u

/* Read 512 bytes from byte 0x500 of PFN 0x27fc3e to byte 0xa00.
 * No input. Methods sit at byte 0x900. The release writes
 * 0x535155c0 at byte 0x980. GPFIFO slot 127. GPPut becomes 128.
 * Token 0x59 is written once. Send put stays 0x308. Byte 0,
 * byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte 0x110,
 * byte 0x180, byte 0x200, byte 0x240, byte 0x2c0, byte 0x300,
 * byte 0x400, byte 0x480, and byte 0x500 stay. This is a finished
 * GPU command when byte 0xa00 is 0x53515541, byte 0x980 is
 * 0x535155c0, and GPPut is 128. page300 is dest+256, and
 * 0x53515541 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_SRC512 0x0022e38cu

/* Read 256 bytes from byte 0xd00 of PFN 0x27fc3c to byte 0xf00.
 * No input. Methods sit at byte 0xe00. The release writes
 * 0x535155d2 at byte 0xe80. GPFIFO slot 145. GPPut becomes 146.
 * Token 0x59 is written once. Send put stays 0x338. Recv put
 * stays 0x2c8. page300 stays 0, and that 0 is success. Byte 0,
 * byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte 0x110, byte
 * 0x180, byte 0x200, byte 0x240, byte 0x2c0, byte 0x300, byte
 * 0x400, byte 0x480, byte 0x500, byte 0x900, byte 0x980, byte
 * 0xa00, byte 0xc00, byte 0xc80, and byte 0xd00 stay. This is a
 * finished GPU command when byte 0xf00 is 0x53515541, byte 0xe80
 * is 0x535155d2, and GPPut is 146. page380 is dest+204, and
 * 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_TAIL 0x0022e3ecu

/* Read 256 bytes from byte 0xa00 of PFN 0x27fc3c to byte 0xd00.
 * No input. Methods sit at byte 0xc00. The release writes
 * 0x535155d1 at byte 0xc80. GPFIFO slot 144. GPPut becomes 145.
 * Token 0x59 is written once. Send put stays 0x338. Recv put
 * stays 0x2c8. page300 stays 0, and that 0 is success. Byte 0,
 * byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte 0x110, byte
 * 0x180, byte 0x200, byte 0x240, byte 0x2c0, byte 0x300, byte
 * 0x400, byte 0x480, byte 0x500, byte 0x900, byte 0x980, and byte
 * 0xa00 stay. This is a finished GPU command when byte 0xd00 is
 * 0x53515541, byte 0xc80 is 0x535155d1, and GPPut is 145.
 * page380 is dest+204, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_SRC256 0x0022e3e8u

/* Read 512 bytes from byte 0x500 of PFN 0x27fc3c to byte 0xa00.
 * No input. Methods sit at byte 0x900. The release writes
 * 0x535155d0 at byte 0x980. GPFIFO slot 143. GPPut becomes 144.
 * Token 0x59 is written once. Send put stays 0x338. Recv put
 * stays 0x2c8. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, byte 0x200, byte 0x240, byte
 * 0x2c0, byte 0x300, byte 0x400, byte 0x480, and byte 0x500 stay.
 * This is a finished GPU command when byte 0xa00 is 0x53515541,
 * byte 0x980 is 0x535155d0, and GPPut is 144. page300 is dest+256,
 * and 0x53515541 there is success. page380 is dest+268, and
 * 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_SRC512 0x0022e3e4u

/* Copy 1024 bytes from 0x100100000 to byte 0x500 of PFN 0x27fc3c.
 * No input. Methods sit at byte 0x400. The release writes
 * 0x535155cf at byte 0x480. GPFIFO slot 142. GPPut becomes 143.
 * Token 0x59 is written once. Send put stays 0x338. Recv put
 * stays 0x2c8. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, byte 0x200, byte 0x240, byte
 * 0x2c0, and byte 0x300 stay. This is a finished GPU command
 * when byte 0x500 is 0x53515541, byte 0x480 is 0x535155cf, and
 * GPPut is 143. page300 is dest+256, and 0x53515541 there is
 * success. page380 is dest+268, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_DMA1024 0x0022e3e0u

/* Copy 256 bytes from 0x100100000 to byte 0x300 of PFN 0x27fc3c.
 * No input. Methods sit at byte 0x240. The release writes
 * 0x535155ce at byte 0x2c0. GPFIFO slot 141. GPPut becomes 142.
 * Token 0x59 is written once. Send put stays 0x338. Recv put
 * stays 0x2c8. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, and byte 0x200 stay. This is a
 * finished GPU command when byte 0x300 is 0x53515541, byte 0x2c0
 * is 0x535155ce, and GPPut is 142. page300 is dest+128, and
 * 0x53515541 there is success. page380 is dest+204, and
 * 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_DMA256 0x0022e3dcu

/* Copy 64 bytes from 0x100100000 to byte 0x200 of PFN 0x27fc3c.
 * No input. Methods sit at byte 0x110. The release writes
 * 0x535155cd at byte 0x180. GPFIFO slot 140. GPPut becomes 141.
 * Token 0x59 is written once. Send put stays 0x338. Recv put
 * stays 0x2c8. Byte 0, byte 0x40, byte 0x60, byte 0x100, and
 * byte 0xe0 stay. This is a finished GPU command when byte 0x200
 * is 0x53515541, byte 0x180 is 0x535155cd, and GPPut is 141.
 * page300 is dest+32, and 0x53515541 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_DMA64 0x0022e3d8u

/* Copy 16 bytes from 0x100100000 to byte 0x100 of PFN 0x27fc3c.
 * No input. Methods sit at byte 0x60. The release writes
 * 0x535155cc at byte 0xe0. GPFIFO slot 139. GPPut becomes 140.
 * Token 0x59 is written once. Send put stays 0x338. Recv put
 * stays 0x2c8. Byte 0 and byte 0x40 stay the host release.
 * This is a finished GPU command when byte 0x100 is 0x53515541,
 * byte 0xe0 is 0x535155cc, and GPPut is 140. page300 is dest+8,
 * and 0x53515545 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_DMA 0x0022e3d4u

/* One host release on PFN 0x27fc3c. No input. Methods sit at
 * byte 0. The release writes 0x535155cb at byte 0x40. GPFIFO
 * slot 138. GPPut becomes 139. Token 0x59 is written once.
 * Send put stays 0x338. Recv put stays 0x2c8. This is a
 * finished GPU command when byte 0x40 is 0x535155cb and GPPut
 * is 139. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_SEMA 0x0022e3d0u

/* Function 14 maps PFN 0x27fc3c at 0x100640000. No input. The
 * live ring is the function 52 reply at put 0x330. Virtual
 * object 0xc1d90016. Memory handle 0xc1d30019. Sequence 103.
 * Put moves 0x330 -> 0x338. Does not ring token 0x59 and does
 * not write a GPFIFO slot. GPPut stays 138. Slot 138 stays
 * zero. Printed page300 of 0x53515552 is success. The page
 * stays zero. This is a map, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_MAP 0x0022e3ccu

/* Function 52 for PFN 0x27fc3c. No input. The live ring is the
 * function 4 reply at put 0x328. Virtual object 0xc1d90016.
 * Sequence 102. Put moves 0x328 -> 0x330. The host chooses the
 * GPU offset. Does not ring token 0x59 and does not write a
 * GPFIFO slot. GPPut stays 138. Slot 138 stays zero. Printed
 * page300 of 0x53515552 is success. PFN 0x27fc3c stays zero.
 * This is a VA reservation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH17_VIRT 0x0022e3c8u

/* Read 256 bytes from byte 0xd00 to byte 0xf00 of PFN 0x27fc3a.
 * Methods sit at byte 0xe00. The release writes 0x535155e2 at
 * byte 0xe80. GPFIFO slot 161. GPPut becomes 162. Token 0x59
 * is written once. Send put stays 0x368. Recv put stays 0x2f8.
 * page300 stays 0, and that 0 is success. Byte 0, byte 0x40,
 * byte 0x60, byte 0x100, byte 0xe0, byte 0x110, byte 0x180,
 * byte 0x200, byte 0x240, byte 0x2c0, byte 0x300, byte 0x400,
 * byte 0x480, byte 0x500, byte 0x900, byte 0x980, byte 0xa00,
 * byte 0xc00, byte 0xc80, and byte 0xd00 stay. This is a
 * finished GPU command when byte 0xf00 is 0x53515541, byte
 * 0xe80 is 0x535155e2, and GPPut is 162. page380 is dest+204,
 * and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_TAIL 0x0022e444u

/* Read 256 bytes from byte 0xa00 to byte 0xd00 of PFN 0x27fc3a.
 * Methods sit at byte 0xc00. The release writes 0x535155e1 at
 * byte 0xc80. GPFIFO slot 160. GPPut becomes 161. Token 0x59
 * is written once. Send put stays 0x368. Recv put stays 0x2f8.
 * page300 stays 0, and that 0 is success. Byte 0, byte 0x40,
 * byte 0x60, byte 0x100, byte 0xe0, byte 0x110, byte 0x180,
 * byte 0x200, byte 0x240, byte 0x2c0, byte 0x300, byte 0x400,
 * byte 0x480, byte 0x500, byte 0x900, byte 0x980, and byte
 * 0xa00 stay. This is a finished GPU command when byte 0xd00
 * is 0x53515541, byte 0xc80 is 0x535155e1, and GPPut is 161.
 * page380 is dest+204, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_SRC256 0x0022e440u

/* Read 512 bytes from byte 0x500 to byte 0xa00 of PFN 0x27fc3a.
 * Methods sit at byte 0x900. The release writes 0x535155e0 at
 * byte 0x980. GPFIFO slot 159. GPPut becomes 160. Token 0x59
 * is written once. Send put stays 0x368. Recv put stays 0x2f8.
 * Byte 0, byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte
 * 0x110, byte 0x180, byte 0x200, byte 0x240, byte 0x2c0, byte
 * 0x300, byte 0x400, byte 0x480, and byte 0x500 stay. This is a
 * finished GPU command when byte 0xa00 is 0x53515541, byte
 * 0x980 is 0x535155e0, and GPPut is 160. page300 is dest+256,
 * and 0x53515541 there is success. page380 is dest+268, and
 * 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_SRC512 0x0022e43cu

/* Copy 1024 bytes from 0x100100000 to byte 0x500 of PFN 0x27fc3a.
 * Methods sit at byte 0x400. The release writes 0x535155df at
 * byte 0x480. GPFIFO slot 158. GPPut becomes 159. Token 0x59
 * is written once. Send put stays 0x368. Recv put stays 0x2f8.
 * Byte 0, byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte
 * 0x110, byte 0x180, byte 0x200, byte 0x240, byte 0x2c0, and
 * byte 0x300 stay. This is a finished GPU command when byte
 * 0x500 is 0x53515541, byte 0x480 is 0x535155df, and GPPut is
 * 159. page300 is dest+256, and 0x53515541 there is success.
 * page380 is dest+268, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_DMA1024 0x0022e438u

/* Copy 256 bytes from 0x100100000 to byte 0x300 of PFN 0x27fc3a.
 * Methods sit at byte 0x240. The release writes 0x535155de at
 * byte 0x2c0. GPFIFO slot 157. GPPut becomes 158. Token 0x59
 * is written once. Send put stays 0x368. Recv put stays 0x2f8.
 * Byte 0, byte 0x40, byte 0x60, byte 0x100, byte 0xe0, byte
 * 0x110, byte 0x180, and byte 0x200 stay. This is a finished
 * GPU command when byte 0x300 is 0x53515541, byte 0x2c0 is
 * 0x535155de, and GPPut is 158. page300 is dest+128, and
 * 0x53515541 there is success. page380 is dest+204, and
 * 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_DMA256 0x0022e434u

/* Copy 64 bytes from 0x100100000 to byte 0x200 of PFN 0x27fc3a.
 * Methods sit at byte 0x110. The release writes 0x535155dd at
 * byte 0x180. GPFIFO slot 156. GPPut becomes 157. Token 0x59
 * is written once. Send put stays 0x368. Recv put stays 0x2f8.
 * Byte 0, byte 0x40, byte 0x60, byte 0x100, and byte 0xe0 stay.
 * This is a finished GPU command when byte 0x200 is 0x53515541,
 * byte 0x180 is 0x535155dd, and GPPut is 157. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_DMA64 0x0022e430u

/* Copy 16 bytes from 0x100100000 to byte 0x100 of PFN 0x27fc3a.
 * Methods sit at byte 0x60. The release writes 0x535155dc at
 * byte 0xe0. GPFIFO slot 155. GPPut becomes 156. Token 0x59
 * is written once. Send put stays 0x368. Recv put stays 0x2f8.
 * Byte 0 and byte 0x40 stay the host release. This is a
 * finished GPU command when byte 0x100 is 0x53515541, byte
 * 0xe0 is 0x535155dc, and GPPut is 156. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_DMA 0x0022e42cu

/* One host release on PFN 0x27fc3a. No input. Methods sit at
 * byte 0. The release writes 0x535155db at byte 0x40. GPFIFO
 * slot 154. GPPut becomes 155. Token 0x59 is written once.
 * Send put stays 0x368. Recv put stays 0x2f8. This is a
 * finished GPU command when byte 0x40 is 0x535155db and GPPut
 * is 155. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_SEMA 0x0022e428u

/* Function 14 maps PFN 0x27fc3a at 0x1006c0000. No input. The
 * live ring is the function 52 reply at put 0x360. Virtual
 * object 0xc1d90018. Memory handle 0xc1d3001b. Sequence 109.
 * Put moves 0x360 -> 0x368. Does not ring token 0x59 and does
 * not write a GPFIFO slot. GPPut stays 154. Slot 153 stays
 * 00680e00/00004801. Slot 154 stays zero. Printed page300 of
 * 0x53515552 is success. The page stays zero. This is a map,
 * not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_MAP 0x0022e424u

/* Function 52 for PFN 0x27fc3a. No input. The live ring is the
 * function 4 reply at put 0x358. Virtual object 0xc1d90018 is
 * the requested handle. Sequence 108. Put moves 0x358 -> 0x360.
 * The host chooses the GPU offset. Does not ring token 0x59 and
 * does not write a GPFIFO slot. GPPut stays 154. Slot 153 stays
 * 00680e00/00004801. Slot 154 stays zero. Printed page300 of
 * 0x53515552 is success. PFN 0x27fc3a stays zero. This is a
 * VA reservation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH19_VIRT 0x0022e420u

/* One function 4 for a nineteenth system page. No input. The live
 * ring is the function 14 reply at put 0x350. Handle 0xc1d3001b
 * is the requested handle. The allocator chooses the PFN.
 * Sequence 107. Put moves 0x350 -> 0x358. Rejects 0x27fc3b and
 * every earlier taken PFN. Does not ring token 0x59 and does not
 * write a GPFIFO slot. GPPut stays 154. Slot 153 stays
 * 00680e00/00004801. Slot 154 stays zero. Printed page300 of
 * 0x53515552 is success. This is a page allocation, not a
 * finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH19 0x0022e41cu

/* Read 256 bytes from byte 0xd00 of PFN 0x27fc3b to byte 0xf00.
 * No input. Methods sit at byte 0xe00. The release writes
 * 0x535155da at byte 0xe80. GPFIFO slot 153. GPPut becomes 154.
 * Token 0x59 is written once. Send put stays 0x350. Recv put
 * stays 0x2e0. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, byte 0x200, byte 0x240, byte
 * 0x2c0, byte 0x300, byte 0x400, byte 0x480, byte 0x500, byte
 * 0x900, byte 0x980, byte 0xa00, byte 0xc00, byte 0xc80, and
 * byte 0xd00 stay. This is a finished GPU command when byte
 * 0xf00 is 0x53515541, byte 0xe80 is 0x535155da, and GPPut is
 * 154. page300 stays 0, and that 0 is success. page380 is
 * dest+204, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_TAIL 0x0022e418u

/* Read 256 bytes from byte 0xa00 of PFN 0x27fc3b to byte 0xd00.
 * No input. Methods sit at byte 0xc00. The release writes
 * 0x535155d9 at byte 0xc80. GPFIFO slot 152. GPPut becomes 153.
 * Token 0x59 is written once. Send put stays 0x350. Recv put
 * stays 0x2e0. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, byte 0x200, byte 0x240, byte
 * 0x2c0, byte 0x300, byte 0x400, byte 0x480, byte 0x500, byte
 * 0x900, byte 0x980, and byte 0xa00 stay. This is a finished GPU
 * command when byte 0xd00 is 0x53515541, byte 0xc80 is
 * 0x535155d9, and GPPut is 153. page300 stays 0, and that 0 is
 * success. page380 is dest+204, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_SRC256 0x0022e414u

/* Read 512 bytes from byte 0x500 of PFN 0x27fc3b to byte 0xa00.
 * No input. Methods sit at byte 0x900. The release writes
 * 0x535155d8 at byte 0x980. GPFIFO slot 151. GPPut becomes 152.
 * Token 0x59 is written once. Send put stays 0x350. Recv put
 * stays 0x2e0. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, byte 0x200, byte 0x240, byte
 * 0x2c0, byte 0x300, byte 0x400, byte 0x480, and byte 0x500
 * stay. This is a finished GPU command when byte 0xa00 is
 * 0x53515541, byte 0x980 is 0x535155d8, and GPPut is 152.
 * page300 is dest+256, and 0x53515541 there is success.
 * page380 is dest+268, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_SRC512 0x0022e410u

/* Copy 1024 bytes from 0x100100000 to byte 0x500 of PFN 0x27fc3b.
 * No input. Methods sit at byte 0x400. The release writes
 * 0x535155d7 at byte 0x480. GPFIFO slot 150. GPPut becomes 151.
 * Token 0x59 is written once. Send put stays 0x350. Recv put
 * stays 0x2e0. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, byte 0x200, byte 0x240, byte
 * 0x2c0, and byte 0x300 stay. This is a finished GPU command
 * when byte 0x500 is 0x53515541, byte 0x480 is 0x535155d7, and
 * GPPut is 151. page300 is dest+256, and 0x53515541 there is
 * success. page380 is dest+268, and 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_DMA1024 0x0022e40cu

/* Copy 256 bytes from 0x100100000 to byte 0x300 of PFN 0x27fc3b.
 * No input. Methods sit at byte 0x240. The release writes
 * 0x535155d6 at byte 0x2c0. GPFIFO slot 149. GPPut becomes 150.
 * Token 0x59 is written once. Send put stays 0x350. Recv put
 * stays 0x2e0. Byte 0, byte 0x40, byte 0x60, byte 0x100, byte
 * 0xe0, byte 0x110, byte 0x180, and byte 0x200 stay. This is a
 * finished GPU command when byte 0x300 is 0x53515541, byte 0x2c0
 * is 0x535155d6, and GPPut is 150. page300 is dest+128, and
 * 0x53515541 there is success. page380 is dest+204, and
 * 0x53515546 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_DMA256 0x0022e408u

/* Copy 64 bytes from 0x100100000 to byte 0x200 of PFN 0x27fc3b.
 * No input. Methods sit at byte 0x110. The release writes
 * 0x535155d5 at byte 0x180. GPFIFO slot 148. GPPut becomes 149.
 * Token 0x59 is written once. Send put stays 0x350. Recv put
 * stays 0x2e0. Byte 0, byte 0x40, byte 0x60, byte 0x100, and
 * byte 0xe0 stay. This is a finished GPU command when byte
 * 0x200 is 0x53515541, byte 0x180 is 0x535155d5, and GPPut is
 * 149. page300 is dest+32, and 0x53515541 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_DMA64 0x0022e404u

/* Copy 16 bytes from 0x100100000 to byte 0x100 of PFN 0x27fc3b.
 * No input. Methods sit at byte 0x60. The release writes
 * 0x535155d4 at byte 0xe0. GPFIFO slot 147. GPPut becomes 148.
 * Token 0x59 is written once. Send put stays 0x350. Recv put
 * stays 0x2e0. Byte 0 and byte 0x40 stay the host release.
 * This is a finished GPU command when byte 0x100 is 0x53515541,
 * byte 0xe0 is 0x535155d4, and GPPut is 148. page300 is dest+8,
 * and 0x53515545 there is success. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_DMA 0x0022e400u

/* One host release on PFN 0x27fc3b. No input. Methods sit at
 * byte 0. The release writes 0x535155d3 at byte 0x40. GPFIFO
 * slot 146. GPPut becomes 147. Token 0x59 is written once.
 * Send put stays 0x350. Recv put stays 0x2e0. This is a
 * finished GPU command when byte 0x40 is 0x535155d3 and GPPut
 * is 147. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_SEMA 0x0022e3fcu

/* Function 14 maps PFN 0x27fc3b at 0x100680000. No input. The
 * live ring is the function 52 reply at put 0x348. Virtual
 * object 0xc1d90017. Memory handle 0xc1d3001a. Sequence 106.
 * Put moves 0x348 -> 0x350. Does not ring token 0x59 and does
 * not write a GPFIFO slot. GPPut stays 146. Slot 146 stays
 * zero. Printed page300 of 0x53515552 is success. The page
 * stays zero. This is a map, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_MAP 0x0022e3f8u

/* Function 52 for PFN 0x27fc3b. No input. The live ring is the
 * function 4 reply at put 0x340. Virtual object 0xc1d90017.
 * Sequence 105. Put moves 0x340 -> 0x348. The host chooses the
 * GPU offset. Does not ring token 0x59 and does not write a
 * GPFIFO slot. GPPut stays 146. Slot 145 stays
 * 00640e00/00004801. Slot 146 stays zero. Printed page300 of
 * 0x53515552 is success. PFN 0x27fc3b stays zero. This is a
 * VA reservation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH18_VIRT 0x0022e3f4u

/* One function 4 for an eighteenth system page. No input. The live
 * ring is the function 14 reply at put 0x338. Handle 0xc1d3001a.
 * Sequence 104. Put moves 0x338 -> 0x340. Rejects 0x27fc3c,
 * 0x27fc3d, and 0x27fc3e. Does not ring token 0x59 and does not
 * write a GPFIFO slot. GPPut stays 146. Slot 146 stays zero.
 * Printed page300 of 0x53515552 is success. This is a page
 * allocation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH18 0x0022e3f0u

/* One function 4 for a seventeenth system page. No input. The live
 * ring is the function 14 reply at put 0x320. Handle 0xc1d30019.
 * Sequence 101. Put moves 0x320 -> 0x328. Rejects 0x27fc3d,
 * 0x27fc3e, and 0x27fc3f. Does not ring token 0x59 and does not
 * write a GPFIFO slot. GPPut stays 138. Slot 138 stays zero.
 * Printed page300 of 0x53515552 is success. This is a page
 * allocation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH17 0x0022e3c4u

/* One 256-byte tail on PFN 0x27fc3d. No input. Methods sit at
 * byte 0xe00. The release writes 0x535155ca at byte 0xe80.
 * GPFIFO slot 137. GPPut becomes 138. Token 0x59 is written
 * once. Send put stays 0x320. page300 stays 0, and that 0 is
 * success. This is a finished GPU command when byte 0xf00 is
 * 0x53515541, byte 0xe80 is 0x535155ca, and GPPut is 138. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_TAIL 0x0022e3c0u

/* One 256-byte read on PFN 0x27fc3d. No input. Methods sit at
 * byte 0xc00. The release writes 0x535155c9 at byte 0xc80.
 * GPFIFO slot 136. GPPut becomes 137. Token 0x59 is written
 * once. Send put stays 0x320. page300 stays 0, and that 0 is
 * success. This is a finished GPU command when byte 0xd00 is
 * 0x53515541, byte 0xc80 is 0x535155c9, and GPPut is 137. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_SRC256 0x0022e3bcu

/* One 512-byte read on PFN 0x27fc3d. No input. Methods sit at
 * byte 0x900. The release writes 0x535155c8 at byte 0x980.
 * GPFIFO slot 135. GPPut becomes 136. Token 0x59 is written
 * once. Send put stays 0x320. Byte 0, byte 0x40, byte 0x60,
 * byte 0x100, byte 0xe0, byte 0x110, byte 0x180, byte 0x200,
 * byte 0x240, byte 0x2c0, byte 0x300, byte 0x400, byte 0x480,
 * and byte 0x500 stay. page300 is dest+256, and 0x53515541
 * there is success. This is a finished GPU command when byte
 * 0xa00 is 0x53515541, byte 0x980 is 0x535155c8, and GPPut is
 * 136. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_SRC512 0x0022e3b8u

/* One 1024-byte copy on PFN 0x27fc3d. No input. Methods sit at
 * byte 0x400. The release writes 0x535155c7 at byte 0x480.
 * GPFIFO slot 134. GPPut becomes 135. Token 0x59 is written
 * once. Send put stays 0x320. Byte 0, byte 0x40, byte 0x60,
 * byte 0x100, byte 0xe0, byte 0x110, byte 0x180, byte 0x200,
 * byte 0x240, byte 0x2c0, and byte 0x300 stay. page300 is
 * dest+256, and 0x53515541 there is success. This is a finished
 * GPU command when byte 0x500 is 0x53515541, byte 0x480 is
 * 0x535155c7, and GPPut is 135. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_DMA1024 0x0022e3b4u

/* One 256-byte copy on PFN 0x27fc3d. No input. Methods sit at
 * byte 0x240. The release writes 0x535155c6 at byte 0x2c0.
 * GPFIFO slot 133. GPPut becomes 134. Token 0x59 is written
 * once. Send put stays 0x320. Byte 0, byte 0x40, byte 0x60,
 * byte 0x100, byte 0xe0, byte 0x110, byte 0x180, and byte 0x200
 * stay. page300 is dest+128, and 0x53515541 there is success.
 * This is a finished GPU command when byte 0x300 is
 * 0x53515541, byte 0x2c0 is 0x535155c6, and GPPut is 134. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_DMA256 0x0022e3b0u

/* One 64-byte copy on PFN 0x27fc3d. No input. Methods sit at
 * byte 0x110. The release writes 0x535155c5 at byte 0x180.
 * GPFIFO slot 132. GPPut becomes 133. Token 0x59 is written
 * once. Send put stays 0x320. Byte 0, byte 0x40, byte 0x60,
 * byte 0x100, and byte 0xe0 stay. page300 is dest+32, and
 * 0x53515541 there is success. This is a finished GPU command
 * when byte 0x200 is 0x53515541, byte 0x180 is 0x535155c5, and
 * GPPut is 133. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_DMA64 0x0022e3acu

/* One 16-byte copy on PFN 0x27fc3d. No input. Methods sit at
 * byte 0x60. The release writes 0x535155c4 at byte 0xe0.
 * GPFIFO slot 131. GPPut becomes 132. Token 0x59 is written
 * once. Send put stays 0x320. Byte 0 and byte 0x40 stay the
 * host release. page300 is dest+8, and 0x53515545 there is
 * success. This is a finished GPU command when byte 0x100 is
 * 0x53515541, byte 0xe0 is 0x535155c4, and GPPut is 132. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_DMA 0x0022e3a8u

/* One host release on PFN 0x27fc3d. No input. Methods sit at
 * byte 0. The release writes 0x535155c3 at byte 0x40. GPFIFO
 * slot 130. GPPut becomes 131. Token 0x59 is written once.
 * Send put stays 0x320. The live ring is the function 14 reply.
 * page200 is the host-release header. page300 of 0x53515552 is
 * the first-push semaphore and is success. This is a finished
 * GPU command when byte 0x40 is 0x535155c3 and GPPut is 131. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_SEMA 0x0022e3a4u

/* Function 14 maps PFN 0x27fc3d at 0x100600000. No input. The
 * live ring is the function 52 reply at put 0x318. Virtual
 * object 0xc1d90015. Memory handle 0xc1d30018. Sequence 100.
 * Put moves 0x318 -> 0x320. Does not ring token 0x59 and does
 * not write a GPFIFO slot. GPPut stays 130. Slot 130 stays
 * zero. Printed page300 of 0x53515552 is success. The page
 * stays zero. This is a map, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_MAP 0x0022e3a0u

/* Function 52 for PFN 0x27fc3d. No input. The live ring is the
 * function 4 reply at put 0x310. Virtual object 0xc1d90015.
 * Sequence 99. Put moves 0x310 -> 0x318. The host chooses the
 * GPU offset. Does not ring token 0x59 and does not write a
 * GPFIFO slot. GPPut stays 130. Slot 130 stays zero. Printed
 * page300 of 0x53515552 is success. PFN 0x27fc3d stays zero.
 * This is a VA reservation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH16_VIRT 0x0022e39cu

/* One function 4 for a sixteenth system page. No input. The live
 * ring is the function 14 reply at put 0x308. Handle 0xc1d30018.
 * Sequence 98. Put moves 0x308 -> 0x310. Rejects 0x27fc3e,
 * 0x27fc3f, and 0x27fc40. Does not ring token 0x59 and does not
 * write a GPFIFO slot. GPPut stays 130. Slot 130 stays zero.
 * Printed page300 of 0x53515552 is success. This is a page
 * allocation, not a finished GPU command. */
#define OSVGPU_IOCTL_POST_CE_PUSH16 0x0022e398u

/* Read 256 bytes from byte 0xd00 of PFN 0x27fc3e to byte 0xf00.
 * No input. Methods sit at byte 0xe00. The release writes
 * 0x535155c2 at byte 0xe80. GPFIFO slot 129. GPPut becomes 130.
 * Token 0x59 is written once. Send put stays 0x308. page300
 * stays 0, and that 0 is success. This is a finished GPU
 * command when byte 0xf00 is 0x53515541, byte 0xe80 is
 * 0x535155c2, and GPPut is 130. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_TAIL 0x0022e394u

/* Read 256 bytes from byte 0xa00 of PFN 0x27fc3e to byte 0xd00.
 * No input. Methods sit at byte 0xc00. The release writes
 * 0x535155c1 at byte 0xc80. GPFIFO slot 128. GPPut becomes 129.
 * Token 0x59 is written once. Send put stays 0x308. page300
 * stays 0, and that 0 is success. This is a finished GPU
 * command when byte 0xd00 is 0x53515541, byte 0xc80 is
 * 0x535155c1, and GPPut is 129. */
#define OSVGPU_IOCTL_POST_CE_PUSH15_SRC256 0x0022e390u





/* Input is two little-endian PFNs: the send ring the host already
 * mapped, then the receive ring. Output is osvgpu_result. A zero-length
 * input runs the first-time descriptor setup instead. */
#define OSVGPU_RETAINED_INPUT_BYTES 8u

#define OSVGPU_STEP_OK 0u
#define OSVGPU_STEP_NO_DEVICE 1u
#define OSVGPU_STEP_BAD_BAR 2u
#define OSVGPU_STEP_MAP 3u
#define OSVGPU_STEP_ALLOC 4u
#define OSVGPU_STEP_ENCODE 5u
#define OSVGPU_STEP_TIMEOUT 6u
#define OSVGPU_STEP_ALREADY 7u
/* The retained send page was not empty, so no doorbell was written. */
#define OSVGPU_STEP_RING 8u

typedef struct osvgpu_result {
    uint32_t step;
    uint32_t ntstatus;
    uint32_t bus;
    uint32_t device;
    uint32_t function;
    uint32_t command_before;
    uint32_t command_after;
    uint32_t bar0_lo;
    uint32_t bar0_hi;
    uint32_t send_pfn;
    uint32_t recv_pfn;
    uint32_t msg_pfn;
    uint32_t header[8];
    /* Messaging-block send lo/hi/put/get, read before this kick. */
    uint32_t host_send[4];
    /* First 16 bytes of the retained send page, before this kick. */
    uint32_t ring_before[4];
    /* First 16 bytes of the retained receive page, before this kick. */
    uint32_t recv_before[4];
    /* Page number written at message offset 0x58. Zero when this call
     * did not keep a page. */
    uint32_t gpu_pfn;
    /* Function 52 writes its GPU offset at payload+0x40. Function 14
     * writes the mapped address at payload+0x28. Both are 0 otherwise. */
    uint32_t va_lo;
    uint32_t va_hi;
    /* Dword at message offset 0x28. Function 186 writes the
     * work-submit token there. Other messages leave their own
     * payload byte in this slot. */
    uint32_t msg_28;
    /* Dword at offset 0x200 of the third mapped page. A pushbuffer
     * peek reads the second semaphore payload there. */
    uint32_t page_200;
    /* Dwords at offsets 0x300 and 0x380 of the third mapped page.
     * A pushbuffer peek reads the inline-copy destination and the
     * completion semaphore there. */
    uint32_t page_300;
    uint32_t page_380;
} osvgpu_result;

#endif
