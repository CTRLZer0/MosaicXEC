# MosaicXEC Dual-Licensing Model

This document defines the intended licensing architecture for MosaicXEC-owned code. It is a project policy document, not a replacement for the applicable license text.

## Goals

MosaicXEC supports the same three distribution channels as Mosaic:

1. **Private Preview** — non-public prerelease builds under `LICENSE-PRIVATE-PREVIEW.md`.
2. **Community** — source releases designated by the project as Community releases under `AGPL-3.0-only`.
3. **Commercial** — MosaicXEC-owned code licensed under `LICENSE-COMMERCIAL.md` plus an applicable Order Form or signed commercial agreement.

The same MosaicXEC-owned source may be offered under more than one license when the Licensor owns or controls the rights required to do so.

## Community licensing

Community releases of MosaicXEC-owned source are intended to remain available under **GNU Affero General Public License v3.0 only (`AGPL-3.0-only`)**.

A recipient who validly receives a Community release under AGPL retains the rights granted by that license for that release. A later commercial program does not revoke those open-source rights.

## Commercial licensing

Organizations that do not want to operate under AGPL obligations may obtain separate commercial rights for MosaicXEC-owned code from an authorized Licensor.

Commercial scope is defined by an Order Form or signed agreement and may include internal deployment, source access, private modifications, redistribution/OEM rights, proprietary embedding, support, maintenance, security-response commitments, and negotiated warranty or liability terms.

No commercial license can grant proprietary rights over Mosaic host code, MosaicX86-64, MosaicAndroid, guest frontends, Apple frameworks, platform SDKs, or any software that the Licensor does not own or control.

## Private Preview

Private Preview builds are prerelease testing artifacts, not Community releases unless expressly designated otherwise. Access may be tied to an invitation, supporter program, sponsorship, Patreon tier, or other authorized testing program.

The Preview license restricts redistribution of MosaicXEC-owned prerelease material while preserving any independent rights supplied by third-party licenses.

## Embedding and third-party boundaries

MosaicXEC is designed to be embedded by independently licensed products and frontends. Linking or embedding MosaicXEC does not change the license of the embedding application or frontend except to the extent required by the license under which MosaicXEC itself is received.

A commercial MosaicXEC license applies only to material for which the Licensor owns or controls the necessary rights. Apple Metal/Foundation frameworks and other platform components remain governed by their platform terms.

## Contributions and relicensing rights

Dual licensing only remains practical if the project has sufficient rights to offer contributed code under both Community and commercial terms.

External contributions therefore require acceptance of the Mosaic Contributor License Agreement in `docs/legal/CONTRIBUTOR_LICENSE_AGREEMENT.md` before merge. The contributor keeps copyright while granting the project broad copyright and patent permissions, including permission to sublicense the contribution under open-source and commercial Mosaic licenses.

A pull request alone is not treated as a copyright assignment or CLA acceptance.

## File-level licensing

MosaicXEC-owned source files should continue to use the Community-tree SPDX identifier `AGPL-3.0-only` where appropriate. A commercial customer receives separate rights by contract; commercial licensing does not require stripping SPDX metadata from source files.

Files containing third-party material must retain all notices required by the applicable upstream license and must not be represented as wholly Mosaic-owned.

## Release checklist

Before any public Community release or external commercial binary distribution:

1. audit repository copyright ownership and accepted contributor agreements;
2. verify every third-party dependency and adapted excerpt;
3. ensure required third-party license and NOTICE material is packaged;
4. confirm source/header notices accurately distinguish Mosaic-owned and third-party material;
5. verify the exact source revision corresponding to the distributed build;
6. publish Community source required by AGPL when distributing under the Community license;
7. use an executed commercial Order Form for proprietary commercial rights; and
8. obtain jurisdiction-specific legal review for final external commercial and Preview terms.

## No automatic relicensing

Moving a file, linking it into another target, vendoring it, installing it as a CMake package, or placing it under another repository does not change its copyright owner or license. Licensing decisions follow provenance and actual rights, not repository layout.
