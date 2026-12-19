/* SPDX-License-Identifier: Apache-2.0 */
package com.mortise.idea.lang;

// 「转到类」（Ctrl+N）的本地兜底：只列类型
public final class MortiseClassContributor extends MortiseChooseByNameContributor {

    public MortiseClassContributor() {
        super(true);
    }
}
