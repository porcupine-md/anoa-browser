# Website only. anoa itself builds with CMake (docs/BUILDING.md):
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
#
# pages/ is a Cloudflare Pages project with no Git integration: merging to
# master publishes nothing. `make publish` deploys it by hand, as in v1.

PAGES_DIR     ?= pages
PAGES_PROJECT ?= anoa-browser
PAGES_URL     ?= https://anoa.jonggrang.dev
WRANGLER      ?= npx --yes wrangler@4

# Not a credential — an account id. The login carries eight accounts, and
# without this wrangler picks none and some subcommands return nothing
# instead of failing. Override it to keep it out of the repo.
CLOUDFLARE_ACCOUNT_ID ?= 9be807bd54837c5a15b24b573061f5bc

.PHONY: help publish site-status

help:
	@echo "make publish       deploy pages/ to Cloudflare Pages ($(PAGES_URL))"
	@echo "make site-status   compare the repo's version with the one the live site shows"
	@echo ""
	@echo "This Makefile only handles the website. Build anoa with CMake: see docs/BUILDING.md"

# Deploys the working tree, not a commit. --branch is the branch you are on:
# Cloudflare treats only master as Production, so this from a feature branch
# gives a preview URL and leaves the live site alone.
publish:
	CLOUDFLARE_ACCOUNT_ID=$(CLOUDFLARE_ACCOUNT_ID) $(WRANGLER) pages deploy $(PAGES_DIR) \
	  --project-name $(PAGES_PROJECT) \
	  --branch "$$(git rev-parse --abbrev-ref HEAD)" \
	  --commit-hash "$$(git rev-parse HEAD)" \
	  --commit-message "$$(git log -1 --format=%s)"
	@$(MAKE) --no-print-directory site-status

# Merged has never meant published here. `publish` ends with this, because a
# deploy that published nothing looks exactly like one that worked. The
# version is kAppVersion in src/common.hpp; the site shows it as
# `latest <b>vX.Y.Z</b>` in index.html.
site-status:
	@want=$$(sed -n 's/.*kAppVersion = "\([^"]*\)".*/\1/p' src/common.hpp); \
	 live=$$(curl -fsS $(PAGES_URL)/ | sed -n 's/.*latest <b>v\([0-9.]*\)<\/b>.*/\1/p' | head -1); \
	 echo "repo: $$want   live: $${live:-unknown}   $(PAGES_URL)"; \
	 [ "$$want" = "$$live" ] || echo "   ^ not the same — the deploy has not landed (or has not propagated yet)"
