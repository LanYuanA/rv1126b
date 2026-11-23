<script setup>
import { computed } from 'vue'
import { withBase } from 'vitepress'
import { sources } from '../sources.mjs'

const props = defineProps({ id: { type: String, required: true } })
const entry = computed(() => sources[props.id])
const dev = import.meta.env.DEV
</script>

<template>
  <details v-if="entry" class="source-jump">
    <summary>跟读源码 · {{ entry[0].split('/').pop() }} 第 {{ entry[1] }} 行</summary>
    <p v-if="dev"><a :href="withBase('/__reader/' + id)" target="_blank" rel="noopener">打开本机 SDK 带行号的代码片段</a></p>
    <p>在工作区根目录用 VS Code 跳转</p>
    <code>code -g atk_dlrv1126b_linux6.1_sdk/{{ entry[0] }}:{{ entry[1] }}</code>
  </details>
</template>

<style scoped>
.source-jump { margin: 1em 0; padding: .65em .9em; border-left: 3px solid var(--vp-c-brand-1); background: var(--vp-c-bg-soft); }
summary { cursor: pointer; font-weight: 600; }
code { overflow-wrap: anywhere; }
</style>
