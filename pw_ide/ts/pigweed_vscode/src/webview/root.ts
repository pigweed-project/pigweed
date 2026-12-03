// Copyright 2025 The Pigweed Authors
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

import { html, css, LitElement } from 'lit';
import { customElement, state } from 'lit/decorators.js';
import { format } from 'timeago.js';
import { filterPreconfiguredTargets } from './targetFilter';

interface vscode {
  postMessage(message: { type: string; data?: any }): void;
}
// declare const vscode: vscode;
declare function acquireVsCodeApi(): vscode;
type ExtensionData = {
  recommended: { id: string; installed: boolean; name: string }[];
  unwanted: { id: string; installed: boolean; name: string }[];
};

type CipdReport = {
  clangdPath?: string;
  bazelPath?: string;
  targetSelected?: string;
  rustTargetSelected?: string;
  isCompileCommandsGenerated?: boolean;
  compileCommandsPath?: string;
  lastBuildPlatformCount?: number;
  activeFileCount?: number;
  availableTargets?: {
    name: string;
    displayName?: string;
    lastGeneratedAt?: string;
    hasCpp?: boolean;
    hasRust?: boolean;
  }[];
  preconfiguredTargets?: {
    label: string;
    displayName?: string;
    hasCpp?: boolean;
    hasRust?: boolean;
  }[];
  isGenerating?: boolean;
  activeGeneratingTarget?: string;
  isStale?: boolean;
};

const vscode =
  typeof acquireVsCodeApi !== 'undefined'
    ? acquireVsCodeApi()
    : {
        postMessage: () => {
          /* no-op for tests */
        },
      };

@customElement('app-root')
export class Root extends LitElement {
  static styles = css`
    :host {
      display: block;
      border: solid 1px gray;
      padding: 16px;
      max-width: 800px;
    }
    .target-list {
      list-style-type: none;
      padding: 0;
      margin: 8px 0;
    }
    .target-list li {
      margin-bottom: 4px;
    }
    .badge {
      font-size: 9px;
      font-weight: bold;
      padding: 2px 6px;
      border-radius: 4px;
      margin-left: 6px;
      display: inline-block;
      text-transform: uppercase;
    }
    .badge-cpp {
      background-color: var(--vscode-statusBarItem-remoteBackground, #007acc);
      color: var(--vscode-statusBarItem-remoteForeground, #ffffff);
    }
    .badge-rust {
      background-color: var(--vscode-button-secondaryBackground, #5f5f5f);
      color: var(--vscode-button-secondaryForeground, #ffffff);
    }
  `;

  @state() extensionData: ExtensionData = { unwanted: [], recommended: [] };
  @state() cipdReport: CipdReport = {};
  @state() selectedPreconfiguredTarget = '';

  createRenderRoot() {
    return this;
  }

  connectedCallback() {
    super.connectedCallback();

    // Initialize selectedPreconfiguredTarget if available
    if (
      this.cipdReport.preconfiguredTargets &&
      this.cipdReport.preconfiguredTargets.length > 0
    ) {
      this.selectedPreconfiguredTarget =
        this.cipdReport.preconfiguredTargets[0].label;
    }
  }

  private _handlePreconfiguredTargetChange(event: Event) {
    const selectElement = event.target as HTMLSelectElement;
    this.selectedPreconfiguredTarget = selectElement.value;
  }

  private _runPreconfiguredTarget(label: string) {
    vscode.postMessage({
      type: 'runPreconfiguredTarget',
      data: label,
    });
  }

  private _selectTarget(e: Event) {
    const select = e.target as HTMLSelectElement;
    vscode.postMessage({ type: 'selectTarget', data: select.value });
  }

  private get _isCodeIntelligenceHealthy(): boolean {
    return !!(
      this.cipdReport.clangdPath &&
      this.cipdReport.bazelPath &&
      this.cipdReport.targetSelected &&
      this.cipdReport.isCompileCommandsGenerated
    );
  }

  private _getTargetDisplayName(name?: string): string {
    if (!name) return 'None';
    const target = this.cipdReport.availableTargets?.find(
      (t) => t.name === name,
    );
    return (
      target?.displayName || name.replace(/____/g, '//').replace(/__/g, ':')
    );
  }

  private get _selectedTargetDisplayName(): string {
    return this._getTargetDisplayName(this.cipdReport.targetSelected);
  }

  private _openDebugDetails(e: MouseEvent) {
    e.preventDefault();
    const mainDetails = this.renderRoot.querySelector(
      '#code-intelligence-details',
    ) as HTMLDetailsElement;
    const debugDetails = this.renderRoot.querySelector(
      '#debug-code-intelligence-details',
    ) as HTMLDetailsElement;

    if (mainDetails) {
      mainDetails.open = true;
    }
    if (debugDetails) {
      debugDetails.open = true;
    }
  }

  private _openDocs(section: string, e?: Event) {
    e?.preventDefault();
    vscode.postMessage({ type: 'openDocs', data: section });
  }

  private _renderCodeIntelligenceStatus() {
    const header = html`<h3>Pigweed C++ Code Intelligence</h3>
      <p class="description">
        Provides C++ code intelligence features like 'Go to Definition' and
        hover help, with accurate results tailored to your selected build
        platform. Learn how
        <a
          href="#"
          @click=${(e: MouseEvent) => this._openDocs('codeIntelligence', e)}
          >Pigweed's C++ code intelligence works</a
        >.
      </p>`;

    const isPreconfigured =
      this.cipdReport.preconfiguredTargets &&
      this.cipdReport.preconfiguredTargets.length > 0;

    // Loading state
    if (Object.keys(this.cipdReport).length === 0) {
      return html` <div class="code-intelligence-status-card">
        ${header}
        <div class="status-line status-info">
          <span>ℹ️</span>
          <span>Loading...</span>
        </div>
      </div>`;
    }

    if (!this.cipdReport.clangdPath) {
      return html` <div class="code-intelligence-status-card">
        ${header}
        <div class="status-line status-error">
          <span>❌</span>
          <span style="color: red">Clangd not found.</span>
          <button
            class="vscode-button"
            @click="${() => {
              vscode.postMessage({
                type: 'retryClangdPath',
              });
            }}"
          >
            Repair
          </button>
        </div>
      </div>`;
    }

    if (!this.cipdReport.bazelPath) {
      return html` <div class="code-intelligence-status-card">
        ${header}
        <div class="status-line status-error">
          <span>❌</span>
          <span style="color: red"
            >Bazel not found. Please ensure Bazel/Bazelisk is installed.</span
          >
        </div>
      </div>`;
    }

    if (!isPreconfigured) {
      return html` <div class="code-intelligence-status-card">
        ${header}
        <div class="status-line status-error">
          <span>❌</span>
          <span style="color: red">
            <a href="#" @click=${(e: MouseEvent) => this._openDocs('home', e)}
              >Configure compile commands in your project</a
            >
          </span>
        </div>
      </div>`;
    }

    // First run / In-progress state
    const currentStepIndex = this.cipdReport.isCompileCommandsGenerated ? 1 : 0;

    const steps = [
      {
        title: 'Select or generate compile commands',
        detail: html`
          <div class="step-detail">
            ${
              isPreconfigured
                ? html`
                    <h4 style="margin-top: 12px; margin-bottom: 6px;">
                      C++ Targets
                    </h4>
                    ${this._renderTargetsTable('cpp')}

                    <h4 style="margin-top: 16px; margin-bottom: 6px;">
                      Rust Targets
                    </h4>
                    ${this._renderTargetsTable('rust')}
                  `
                : html`
                    <p style="margin-top:0;">
                      No preconfigured targets found. Please configure a
                      <code>pw_compile_commands_generator</code> target in
                      <code>BUILD.bazel</code> to enable C++ code intelligence.
                    </p>
                    <p>
                      See the
                      <a
                        href="#"
                        @click=${(e: MouseEvent) => this._openDocs('home', e)}
                        >Pigweed IDE Guide</a
                      >
                      for more details.
                    </p>
                  `
            }
          </div>
        `,
      },
      {
        title: 'Enjoy code intelligence',
        detail: 'Not enabled yet',
      },
    ];

    let statusHtml;
    if (!this.cipdReport.isCompileCommandsGenerated) {
      statusHtml = html`
        <div class="status-line status-error">
          <span>❌</span>
          <span style="color: red"
            >Generate compile commands from below to enable code
            intelligence.</span
          >
        </div>
      `;
    } else if (this.cipdReport.isStale) {
      statusHtml = html`
        <div class="status-line status-warning">
          <span>⚠️</span>
          <span style="color: orange"
            >Code intelligence working but stale.</span
          >
        </div>
      `;
    } else {
      statusHtml = html`
        <div class="status-line status-success">
          <span>✅</span>
          <span style="color: green"
            >Code intelligence configured and working.</span
          >
        </div>
      `;
    }

    return html` <div class="code-intelligence-status-card">
      ${header} ${statusHtml}
      <ol class="status-steps">
        ${steps.map((step, index) => {
          let detailContent;
          if (typeof step.detail === 'string') {
            const detailParts = step.detail.split(/<\/?code>/);
            detailContent =
              detailParts.length === 3
                ? html`${detailParts[0]}<code>${detailParts[1]}</code>${detailParts[2]}`
                : step.detail;
          } else {
            detailContent = step.detail;
          }

          return html`
            <li class=${index > currentStepIndex ? 'step-dimmed' : ''}>
              <b>${step.title}</b>
              <div class="step-detail">${detailContent}</div>
            </li>
          `;
        })}
      </ol>
    </div>`;
  }

  @state() isExtensionDisabled = false;

  render() {
    return html`
      ${
        this.isExtensionDisabled
          ? html`
              <div class="disabled-overlay">
                <p>
                  This doesn't look like a Pigweed or a Bazel project.<br />
                  Extension is disabled.
                </p>
                <div
                  class="vscode-button"
                  role="button"
                  @click="${() => {
                    vscode.postMessage({ type: 'fileBug' });
                  }}"
                  @keydown="${(e: KeyboardEvent) => {
                    if (e.key === 'Enter' || e.key === ' ') {
                      vscode.postMessage({ type: 'fileBug' });
                    }
                  }}"
                  tabindex="0"
                >
                  File Bug
                </div>
              </div>
            `
          : ''
      }
      <div class="${this.isExtensionDisabled ? 'blur-content' : ''}">
        ${this._renderCodeIntelligenceStatus()}
        <details id="code-intelligence-details" class="vscode-collapsible">
          <summary>
            <i class="codicon codicon-chevron-right icon-arrow"></i>
            <b class="title"> Code Intelligence </b>
          </summary>
          <div>
            <span>Settings for code navigation and intelligence.</span>
            <div class="container">
              <div class="row"></div>
              </div>

              ${
                this._isCodeIntelligenceHealthy
                  ? html`
                      <div class="row">
                        <div><b>Everything appears to be working</b><br /></div>
                        <div>✅</div>
                      </div>
                    `
                  : html` <div class="row">
                      <div>
                        <b>Still not working?</b><br />
                        <span>See below on what might be wrong.</span>
                      </div>
                    </div>`
              }

              <h3 style="margin-top: 20px; text-transform: uppercase; font-size: 11px; opacity: 0.8;">Debug Information</h3>
              <div id="debug-code-intelligence-details">
                ${
                  this.cipdReport.clangdPath
                    ? html`
                        <div class="row">
                          <div>Restart clangd language server</div>
                          <div>
                            <button
                              class="vscode-button"
                              @click="${() => {
                                vscode.postMessage({
                                  type: 'restartClangd',
                                });
                              }}"
                            >
                              Restart
                            </button>
                          </div>
                        </div>
                      `
                    : ''
                }
                <div class="row">
                  <div>
                    <b>Clangd is available</b><br />
                    <sub>${this.cipdReport.clangdPath || 'N/A'}</sub>
                  </div>
                  <div>
                    ${
                      this.cipdReport.clangdPath
                        ? '✅'
                        : html`
                            <button
                              class="vscode-button"
                              @click="${() => {
                                vscode.postMessage({
                                  type: 'retryClangdPath',
                                });
                              }}"
                            >
                              Repair
                            </button>
                          `
                    }
                  </div>
                </div>
                <div class="row">
                  <div>
                    <b>Bazel is available</b><br />
                    <sub>${this.cipdReport.bazelPath || 'N/A'}</sub>
                  </div>
                  <div>${this.cipdReport.bazelPath ? '✅' : '❌'}</div>
                </div>
                <div class="row">
                  <div>
                    <b>Target is selected</b><br />
                    <sub>${this.cipdReport.targetSelected || 'None'}</sub>
                  </div>
                  <div>${this.cipdReport.targetSelected ? '✅' : '❌'}</div>
                </div>
                <div class="row">
                  <div>
                    <b>compile_commands.json exists</b><br />
                    <sub>${this.cipdReport.compileCommandsPath || 'N/A'}</sub>
                  </div>
                  <div>
                    ${this.cipdReport.isCompileCommandsGenerated ? '✅' : '❌'}
                  </div>
                </div>
              </div>
            </div>
          </div>
        </details>
        <details class="vscode-collapsible">
          <summary>
            <i class="codicon codicon-chevron-right icon-arrow"></i>
            <b class="title"> Recommended Extensions</b>
          </summary>
          <div>
            <div class="container">
              ${
                this.extensionData.recommended.length === 0 &&
                html` <p><i>No recommended extensions found.</i></p> `
              }
              ${this.extensionData.recommended.map(
                (ext) =>
                  html`<div class="row">
                    <div>${ext.name || ext.id}</div>
                    <div>
                      ${
                        !ext.installed
                          ? html`
                              <button
                                class="vscode-button"
                                @click="${() => {
                                  vscode.postMessage({
                                    type: 'openExtension',
                                    data: ext.id,
                                  });
                                }}"
                              >
                                Install
                              </button>
                            `
                          : html`<i>Installed</i>`
                      }
                    </div>
                  </div>`,
              )}
            </div>
            <b>Unwanted Extensions</b><br />
            <div class="container">
              ${
                this.extensionData.unwanted.length === 0 &&
                html` <p><i>No unwanted extensions found.</i></p> `
              }
              ${this.extensionData.unwanted.map(
                (ext) =>
                  html`<div class="row">
                    <div>${ext.name || ext.id}</div>
                    <div>
                      ${
                        ext.installed
                          ? html`
                              <button
                                class="vscode-button"
                                @click="${() => {
                                  vscode.postMessage({
                                    type: 'openExtension',
                                    data: ext.id,
                                  });
                                }}"
                              >
                                Remove
                              </button>
                            `
                          : html`<i>Not Installed</i>`
                      }
                    </div>
                  </div>`,
              )}
            </div>
          </div>
        </details>
        <details class="vscode-collapsible">
          <summary>
            <i class="codicon codicon-chevron-right icon-arrow"></i>
            <b class="title"> Help and Feedback </b>
          </summary>
          <div class="container">
            <div
              class="row link-row"
              @click="${() => {
                vscode.postMessage({ type: 'dumpLogs' });
              }}"
              @keydown=${(e: KeyboardEvent) => {
                if (e.key === ' ' || e.key === 'Enter') {
                  vscode.postMessage({ type: 'dumpLogs' });
                }
              }}
              tabindex="0"
            >
              <span>
                <i class="codicon codicon-notebook"></i> Dump Extension Logs
              </span>
            </div>
            <div
              class="row link-row"
              @click="${() => {
                this._openDocs('bazelGuide');
              }}"
              @keydown=${(e: KeyboardEvent) => {
                if (e.key === ' ' || e.key === 'Enter') {
                  this._openDocs('bazelGuide');
                }
              }}
              tabindex="0"
            >
              <span
                ><i class="codicon codicon-book"></i> View Documentation</span
              >
            </div>
            <div
              class="row link-row"
              @click="${() => {
                vscode.postMessage({ type: 'fileBug' });
              }}"
              @keydown=${(e: KeyboardEvent) => {
                if (e.key === ' ' || e.key === 'Enter') {
                  vscode.postMessage({ type: 'fileBug' });
                }
              }}
              tabindex="0"
            >
              <span>
                <i class="codicon codicon-bug"></i> Report a Bug / Request a
                Feature
              </span>
            </div>
          </div>
        </details>
      </div>
    `;
  }

  private _renderTargetsTable(langType: 'cpp' | 'rust') {
    const isPreconfigured =
      this.cipdReport.preconfiguredTargets &&
      this.cipdReport.preconfiguredTargets.length > 0;

    if (!isPreconfigured) return html``;

    const targets = filterPreconfiguredTargets(
      this.cipdReport.preconfiguredTargets,
      langType,
    );

    if (!targets || targets.length === 0) {
      return html`<p
        style="margin: 4px 0; opacity: 0.7; font-style: italic; font-size: 12px; padding-left: 8px;"
      >
        No preconfigured targets found for
        ${langType === 'cpp' ? 'C++' : 'Rust'}.
      </p>`;
    }

    return html`
      <table
        class="targets-table"
        style="width: 100%; border-collapse: collapse; margin-top: 4px; margin-bottom: 8px;"
      >
        <thead>
          <tr
            style="text-align: left; border-bottom: 1px solid var(--vscode-panel-border);"
          >
            <th style="padding: 6px 8px;">Target</th>
            <th style="padding: 6px 8px;">Last generated at</th>
            <th style="padding: 6px 8px;">Action</th>
          </tr>
        </thead>
        <tbody>
          ${targets.map((target) => {
            const matchedTarget = this.cipdReport.availableTargets?.find(
              (t) =>
                (t.displayName &&
                  target.displayName &&
                  t.displayName === target.displayName) ||
                t.name === target.label ||
                t.name ===
                  target.label.replace(/\//g, '__').replace(/:/g, '__'),
            );
            const isGenerated =
              !!matchedTarget &&
              (langType === 'cpp'
                ? !!matchedTarget.hasCpp
                : !!matchedTarget.hasRust);
            const lastGeneratedAt = isGenerated
              ? matchedTarget?.lastGeneratedAt
              : undefined;
            const formattedTime = lastGeneratedAt
              ? format(lastGeneratedAt)
              : 'Never';
            const fullTime = lastGeneratedAt
              ? new Date(lastGeneratedAt).toLocaleString()
              : 'Never';
            const isTargetGenerating =
              this.cipdReport.isGenerating &&
              this.cipdReport.activeGeneratingTarget === target.label;

            const isActive =
              matchedTarget &&
              isGenerated &&
              (langType === 'cpp'
                ? this.cipdReport.targetSelected === matchedTarget.name
                : this.cipdReport.rustTargetSelected === matchedTarget.name);

            const rowStyle = `
                border-bottom: 1px solid var(--vscode-panel-border);
                cursor: ${isGenerated ? 'pointer' : 'not-allowed'};
                background-color: ${
                  isActive
                    ? 'var(--vscode-list-activeSelectionBackground)'
                    : 'transparent'
                };
                color: ${
                  isActive
                    ? 'var(--vscode-list-activeSelectionForeground)'
                    : 'inherit'
                };
                ${isActive ? 'font-weight: 600;' : ''}
              `;

            return html`
              <tr
                style="${rowStyle}"
                @click=${() => {
                  if (isGenerated && matchedTarget) {
                    vscode.postMessage({
                      type:
                        langType === 'cpp'
                          ? 'selectTarget'
                          : 'selectRustTarget',
                      data: matchedTarget.name,
                    });
                  }
                }}
              >
                <td
                  style="padding: 6px 8px; border-left: 3px solid ${
                    isActive ? 'var(--vscode-button-background)' : 'transparent'
                  };"
                >
                  ${target.displayName || target.label}
                  ${
                    langType === 'cpp' && matchedTarget?.hasCpp
                      ? html`<span class="badge badge-cpp">C++</span>`
                      : ''
                  }
                  ${
                    langType === 'rust' && matchedTarget?.hasRust
                      ? html`<span class="badge badge-rust">Rust</span>`
                      : ''
                  }
                </td>
                <td style="padding: 6px 8px;" title="${fullTime}">
                  ${formattedTime}
                </td>
                <td style="padding: 6px 8px;">
                  <button
                    class="vscode-button"
                    style="padding: 2px 8px; font-size: 11px; min-width: auto;"
                    ?disabled=${this.cipdReport.isGenerating}
                    @click=${(e: Event) => {
                      e.stopPropagation();
                      this._runPreconfiguredTarget(target.label);
                    }}
                  >
                    ${
                      isTargetGenerating
                        ? 'Generating...'
                        : isGenerated
                          ? 'Regenerate'
                          : 'Generate'
                    }
                  </button>
                </td>
              </tr>
            `;
          })}
        </tbody>
      </table>
    `;
  }

  async firstUpdated() {
    window.addEventListener(
      'message',
      (e: MessageEvent<{ type: string; data: any }>) => {
        const message = e.data;
        const { type } = message;
        if (type === 'extensionData') {
          this.extensionData = message.data;
        } else if (type === 'extensionDisabled') {
          this.isExtensionDisabled = message.data;
          this.requestUpdate();
        } else if (type === 'cipdReport') {
          this.cipdReport = message.data;

          if (
            !this.selectedPreconfiguredTarget &&
            this.cipdReport.preconfiguredTargets &&
            this.cipdReport.preconfiguredTargets.length > 0
          ) {
            this.selectedPreconfiguredTarget =
              this.cipdReport.preconfiguredTargets[0].label;
          }

          this.requestUpdate();
        }
      },
      false,
    );

    vscode.postMessage({ type: 'getExtensionData' });
    vscode.postMessage({ type: 'getCipdReport' });
  }
}
