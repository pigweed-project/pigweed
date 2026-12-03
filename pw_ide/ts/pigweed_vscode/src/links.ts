// Copyright 2024 The Pigweed Authors
//
// Licensed under the Apache License, Version 2.0 (the "License"); you may not
// use this file except in compliance with the License. You may obtain a copy of
// the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

import * as vscode from 'vscode';

export const PIGWEED_DOCS_BASE_URL = 'https://pigweed.dev';
export const PIGWEED_ISSUES_BASE_URL = 'https://issues.pigweed.dev';

export const PW_IDE_DOCS_ROOT_URL = `${PIGWEED_DOCS_BASE_URL}/pw_ide`;
export const PW_IDE_BAZEL_GUIDE_URL = `${PW_IDE_DOCS_ROOT_URL}/guide/bazel`;

export const DOCS_URLS = {
  home: `${PW_IDE_DOCS_ROOT_URL}/`,
  bazelGuide: `${PW_IDE_BAZEL_GUIDE_URL}/`,
  codeIntelligence: `${PW_IDE_BAZEL_GUIDE_URL}/usage.html#code-intelligence`,
  troubleshooting: `${PW_IDE_BAZEL_GUIDE_URL}/troubleshooting.html`,
} as const;

export type DocsSection = keyof typeof DOCS_URLS;

export const TROUBLESHOOTING_ANCHORS = {
  projectType: 'project-type',
  projectRoot: 'project-root',
  failedToRefreshCodeIntelligence: 'failed-to-refresh-code-intelligence',
  bazelNoTargets: 'bazel-no-targets',
} as const;

export type TroubleshootingAnchor =
  (typeof TROUBLESHOOTING_ANCHORS)[keyof typeof TROUBLESHOOTING_ANCHORS];

export const BUG_REPORT_URL = `${PIGWEED_ISSUES_BASE_URL}/issues/new?component=1194524&template=1911548`;

export function isDocsSection(value: unknown): value is DocsSection {
  return (
    typeof value === 'string' &&
    Object.prototype.hasOwnProperty.call(DOCS_URLS, value)
  );
}

/**
 * Open the bug report template in the user's browser.
 */
export function fileBug(): Thenable<boolean> {
  return vscode.env.openExternal(vscode.Uri.parse(BUG_REPORT_URL));
}

/**
 * Open a Pigweed IDE documentation page in the user's browser.
 */
export function openDocs(
  section: DocsSection = 'bazelGuide',
): Thenable<boolean> {
  return vscode.env.openExternal(vscode.Uri.parse(DOCS_URLS[section]));
}

export const troubleshootingLink = (anchor: TroubleshootingAnchor): string =>
  `${DOCS_URLS.troubleshooting}#${anchor}`;

export function launchTroubleshootingLink(
  anchor: TroubleshootingAnchor,
): Thenable<boolean> {
  return vscode.env.openExternal(vscode.Uri.parse(troubleshootingLink(anchor)));
}
