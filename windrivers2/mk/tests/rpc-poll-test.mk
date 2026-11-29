# Host test of the miniport's RPC wait pacing (include/osvgpu/rpc_poll.h).
.PHONY: rpc-poll-test
rpc-poll-test: $(BUILD)/test_rpc_poll
	$(BUILD)/test_rpc_poll

$(BUILD)/test_rpc_poll: tests/test_rpc_poll.c include/osvgpu/rpc_poll.h mk/tests/rpc-poll-test.mk
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -o $@ tests/test_rpc_poll.c
