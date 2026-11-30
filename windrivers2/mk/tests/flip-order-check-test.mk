.PHONY: flip-order-check-test
flip-order-check-test:
	PYTHONDONTWRITEBYTECODE=1 python3 -B tests/test_check_flip_order.py
