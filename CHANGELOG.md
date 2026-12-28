# Changelog

## [0.7.2](https://github.com/szTheory/ovadrive/compare/v0.7.1...v0.7.2) (2026-12-28)


### Bug Fixes

* **25:** start the release train only for this repository's own pushes ([8b374eb](https://github.com/szTheory/ovadrive/commit/8b374eb2950b0a090a73ca06893f3b1368f9b3e5))
* **25:** start the release train only for this repository's own pushes ([61a94b4](https://github.com/szTheory/ovadrive/commit/61a94b42fb8d5e8d3a734efd0832e423a4a2b59a))

## [0.7.1](https://github.com/szTheory/ovadrive/compare/v0.7.0...v0.7.1) (2026-12-28)


### Bug Fixes

* **25:** let release-please write the version into the release notes ([9bb99e8](https://github.com/szTheory/ovadrive/commit/9bb99e84d0524ea7b7dc4662f6b6c5d91e6c4dbd))
* **25:** log the resolver block and document the notes rewrite ([d08ec51](https://github.com/szTheory/ovadrive/commit/d08ec515504cd44ab31eabd1fc549ae8414ba034))
* **25:** refuse notes that release-please would leave stale or damage ([f35ac31](https://github.com/szTheory/ovadrive/commit/f35ac31b70e47453d857599942de099d60edd6e1))
* **25:** update release notes version through release-please ([b3d71ae](https://github.com/szTheory/ovadrive/commit/b3d71ae0da75df348764433c29331872405f37d8))

## [0.7.0](https://github.com/szTheory/ovadrive/compare/v0.6.0...v0.7.0) (2026-12-24)


### Features

* **25-01:** lint the release train's shape and record the maintainer flow ([64d47d5](https://github.com/szTheory/ovadrive/commit/64d47d5b774386ccbdf5109233dddddf6da53c98))
* **25-01:** refuse unsafe preflight conditions and track the release environment ([4a33ed6](https://github.com/szTheory/ovadrive/commit/4a33ed60858985e1e0219f3856da6d0a8146b150))
* **25-01:** resolve the release draft by id and re-gate its exact SHA ([fa8a69f](https://github.com/szTheory/ovadrive/commit/fa8a69f4e3772773ad4e151c7c904598aac325f1))
* **25-02:** attest the archive with a pinned action ([e699a35](https://github.com/szTheory/ovadrive/commit/e699a35dfac19a40736b9df0ec1040393cda9ad8))
* **25-02:** make the archive deterministic and versioned by one helper ([00e142b](https://github.com/szTheory/ovadrive/commit/00e142b7dcc79f58713c3624a57f67dac01a5ad4))
* **25-02:** roll the versioned name through every consumer ([75492e9](https://github.com/szTheory/ovadrive/commit/75492e91773f7d9098f5a09111d14978c6a29701))
* **25-03:** gate publish behind the published-bytes capture ([2ad6edb](https://github.com/szTheory/ovadrive/commit/2ad6edb32bcbc0d3817725f914efd7471db20522))
* **25-03:** publish the draft by id, verify the bytes and promote ([10675b2](https://github.com/szTheory/ovadrive/commit/10675b2ce09032e84409f0b7b3ca437690c7ffdc))
* **25:** prefer a GitHub App token for the release PR and merge ([d8314bf](https://github.com/szTheory/ovadrive/commit/d8314bf3c61a5e55b421be4e561d55e3b3d04bdf))
* **25:** unattended release train ([78a35a8](https://github.com/szTheory/ovadrive/commit/78a35a8ef4f9e87a5b5ecead538580c45b219b85))
* **25:** unattended release train ([78a35a8](https://github.com/szTheory/ovadrive/commit/78a35a8ef4f9e87a5b5ecead538580c45b219b85))


### Bug Fixes

* **24:** address code review findings ([a49927f](https://github.com/szTheory/ovadrive/commit/a49927f7dd351221d4c5726d9ad678266220298a))
* **24:** address code review findings ([88bdf2f](https://github.com/szTheory/ovadrive/commit/88bdf2f2a6b9abfbc789bb5a757c93a79ac74f11))
* **25:** assert the missing-digest guard actually exits ([32989cf](https://github.com/szTheory/ovadrive/commit/32989cfdc2e1a0c08f7be093ca1e62f808a25f5a))
* **25:** check the App secrets in a shell step, not an if ([ae0a5f1](https://github.com/szTheory/ovadrive/commit/ae0a5f1d09c1019e1f4cee659eec3c9e2622bb91))
* **25:** CR-01 clear prerelease when promoting to latest ([d994f27](https://github.com/szTheory/ovadrive/commit/d994f279f57b49f1bd1822dbfd4e2dba995088d0))
* **25:** read the release draft with the push access it requires ([43e0a35](https://github.com/szTheory/ovadrive/commit/43e0a35163a8926350ed8cb795a527b04f4eb2c7))
* **25:** run the Windows SHA assertion under bash ([8e9594c](https://github.com/szTheory/ovadrive/commit/8e9594c02c4de5947cd694b71587389e7664a802))
* **25:** upload release assets to the uploads host ([e1ecd5b](https://github.com/szTheory/ovadrive/commit/e1ecd5ba2da8a0d188d7fa6b0a5efebbce11e423))
* **25:** WR-01 derive publish witness tag from VERSION ([728c088](https://github.com/szTheory/ovadrive/commit/728c08807c34637bac54f023b730d1707a3a4077))
* **25:** WR-01 report a published-latest re-run as release=unchanged ([f90a72f](https://github.com/szTheory/ovadrive/commit/f90a72f94a07ce5263f604317fdce9a987f2568b))
* **25:** WR-02 grant promote the attestation read it verifies with ([cd03a2c](https://github.com/szTheory/ovadrive/commit/cd03a2c32fd8ab207cb9f844b8778ffa5f394ca5))
* **25:** WR-02 lint the fail-closed digest guard and attestation reads ([142284e](https://github.com/szTheory/ovadrive/commit/142284e8f6daac4ea186bb8538633b88fd8c0654))
* **25:** WR-03 fail closed on a missing publish digest ([8a64d29](https://github.com/szTheory/ovadrive/commit/8a64d297bf2acd297168b9b04fa4255ce4e57b9e))
* **25:** WR-04 update maintainer doc to the by-id release train ([7ac5595](https://github.com/szTheory/ovadrive/commit/7ac5595f8f6b302cc658857af2d8c9e97b329360))

## 0.6.0 (2026-12-22)

### Features

- Admit the retail-shaped mixed-mode cue and read its first data track at the
  absolute start, proven by an authored matrix and its negative controls.
- Add the private staged replay harness with evidence-derived admission, boot,
  frame and stop axes, a private ledger and a tracked rung floor.
- Add the tracked main ruleset, the Conventional-Commit title check, the
  required-workflow lint and release-please configuration.

### Fixes

- Portable open flags, pread and link checks for the Windows gate.
- Bound the witness path buffers for GCC and the hosted gate.

## 0.5.1 (2026-12-21)

### Fixes

- Correct the Up-input documentation in the release notes, the packaged README
  and the evidence text.

## 0.5.0 (2026-12-20)

### Features

- Land v0.5 on `main` and cut the first package release.
