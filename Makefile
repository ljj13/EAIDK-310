PYTHON ?= python3

.PHONY: test verify verify-custom-source release release-verify reproduce

test:
	$(PYTHON) -m unittest discover -s tests -p 'test_*.py' -v
	$(PYTHON) -m unittest discover -s kernel/linux-6.12.108-zramfix1/tests -p 'test_*.py' -v
	$(PYTHON) -m unittest discover -s bootloader/u-boot-eaidk310/tests -p 'test_*.py' -v
	cd tests/reference/legacy-ota/tests && $(PYTHON) -B -m unittest -v test_bootstate_raw test_eaidk_bootstate test_eaidk_backend test_install_space test_inventory test_prune_staging
	$(PYTHON) -m unittest discover -s tools -p 'test_*.py' -v

verify-custom-source:
	$(PYTHON) tools/verify_custom_source.py --check

verify:
	$(PYTHON) tools/publication_gate.py .
	$(PYTHON) tools/verify_custom_source.py --check
	find kernel bootloader -type f -name '*.sh' -print0 | xargs -0 -n1 bash -n

# Release engineering (P7).  These targets drive real kernel builds and must
# run on Linux (WSL ext4 from a Windows host):
#   wsl.exe -u root -e bash -c "cd <repo> && make release VERSION=6.18.54"
# `make test` / `make verify` stay repository-only and never build a kernel.
release:
	./tools/release-kernel.sh $(VERSION) --clean

release-verify:
	./tools/release-kernel.sh $(VERSION) --verify --resume

reproduce:
	./tools/release-kernel.sh $(VERSION) --clean && \
	./tools/release-kernel.sh $(VERSION) --verify --resume

# Native targets run unprivileged, from a Linux checkout. Each build also
# runs its complete CTest suite; cross builds include the ABI gate.
.PHONY: native-host native-arm64 native-rescue native-test native-sanitize native-package \
        native-verify native-install-staging native-uninstall-staging
native-host:
	bash native/build.sh host Development

native-arm64:
	bash native/build.sh arm64 Full

native-rescue:
	bash native/build.sh arm64 Rescue

native-test: native-host native-arm64 native-rescue

native-sanitize:
	bash native/build.sh host Development sanitize

.PHONY: native-analyze
native-analyze: native-host
	$(PYTHON) -B native/analyze.py "$${EAIDK_HOME:-$$HOME/eaidk310}/build/native/host-Development"

native-verify: native-test native-sanitize native-analyze

native-package: native-arm64
	bash native/artifact.sh package

native-install-staging: native-arm64
	bash native/artifact.sh install

native-uninstall-staging:
	bash native/artifact.sh uninstall
