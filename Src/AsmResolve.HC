U0 AOTGlblsResolve(CCmpCtrl *cc,CAOT *tmpaot)
{
  CAOTCtrl *aotc=cc->aotc;
  CHashFun *tmpf;
#ifdef TARGET_E2K
  CDbgInfo *dbg;
#endif
  CAsmUnresolvedRef *tmpu=aotc->glbl_unresolved,*tmpu1;
  I64 i,j;
  CAOTImportExport *tmpie,*tmpie1;
  CAsmUndefHash *tmpauh;
  CHashExport *tmpex;
  U8 *label;
  Bool undefined;
  CExternUsage *tmpeu,*tmpeu8;

  while (tmpu) {
    label=NULL;
    undefined=FALSE;
    tmpu1=tmpu->next;
    tmpauh=tmpu->asm_undef_hash;
    while (tmpauh) {
      if (tmpauh->hash->type & HTF_UNRESOLVED) {
	tmpex=tmpauh->hash;
	if (tmpex->type & HTT_EXPORT_SYS_SYM&& tmpex->type & HTF_UNRESOLVED &&
	      !(tmpex->type & HTF_IMPORT) &&
	      (tmpf=HashFind(tmpex->str,cc->htc.hash_table_lst,HTT_FUN)) &&
	      !Bt(&tmpf->flags,Cf_EXTERN)) {
	  tmpex->val=tmpf->exe_addr;
	  tmpex->type&=~HTF_UNRESOLVED;
	  label=tmpauh->hash->str;
	} else {
	  if (!(tmpex->type & HTF_IMPORT)) {
	    if (cc->htc.local_var_lst) {
	      tmpex->type|=HTF_GOTO_LABEL;
	      tmpex->use_cnt++;
	    } else {
	      PrintErr("Undefined sym at line:%04d %s\n",
		    tmpu->line_num,tmpex->str);
	      LexExcept(cc);
	    }
	  } else if (undefined) {
	    PrintErr("Two imports in same expression "
		  "not allowed at line:%04d %s\n",
		  tmpu->line_num,tmpex->str);
	    LexExcept(cc);
	  }
	  undefined=TRUE;
	}
      } else
	label=tmpauh->hash->str;
      tmpauh=tmpauh->next;
    }
    //AsmResolve(cc,tmpu,label,undefined); TODO restore ???
    Free(tmpu->machine_code);
    LinkedLstDel(tmpu->asm_undef_hash);
    Free(tmpu);
    tmpu=tmpu1;
  }

  for (i=0;i<=cc->htc.glbl_hash_table->mask;i++) {
    tmpex=cc->htc.glbl_hash_table->body[i];
    while (tmpex) {
      if (tmpex->type & (HTF_IMPORT|HTF_GOTO_LABEL)) {
	if (tmpex->use_cnt && (tmpie=tmpex->ie_lst)) {
	  if (tmpex->type&HTF_GOTO_LABEL)
	    tmpie->flags|=IEF_GOTO_LABEL;
	  if (tmpex->import_name)
	    tmpie->str=StrNew(tmpex->import_name);
	  else
	    tmpie->str=StrNew(tmpex->str);
	  do {
	    tmpie1=tmpie->next;
	    QueIns(tmpie,tmpaot->last_ie);
	  } while (tmpie=tmpie1);
	  tmpex->ie_lst=NULL;
	}
      } else if (tmpex->type & (HTF_EXPORT|HTF_RESOLVE)) {
	if (tmpex->type & HTF_UNRESOLVED) {
	  PrintErr("Undefined sym at %s\n",tmpex->str);
	  LexExcept(cc);
	}
	if (tmpex->type & HTF_RESOLVE) {
	  tmpf=tmpex;
	  tmpeu=tmpf->ext_lst;
	  while (tmpeu) {
	    tmpeu8=tmpeu->next;
	    j=tmpf->exe_addr-(tmpeu->rip+4);
	    AOTStoreCodeU8At(cc,tmpeu->rip,j.u8[0],j.u8[1],j.u8[2],j.u8[3]);
	    Free(tmpeu);
	    tmpeu=tmpeu8;
	  }
	}
	if (tmpex->type & HTF_EXPORT) {
#ifdef TARGET_E2K
          // The compile-time symbol table dies before Cmp serializes the
          // patch stream. Own this small payload with the export record.
          dbg=tmpex->dbg_info;
          if (tmpex->type&HTT_FUN && dbg && dbg->e2k_label_bytes) {
            tmpie=CAlloc(sizeof(CAOTImportExport)+4+dbg->e2k_label_bytes);
            (tmpie+1)(U32 *)[0]=dbg->e2k_label_bytes;
            MemCpy((tmpie+1)(U8 *)+4,dbg->e2k_labels,dbg->e2k_label_bytes);
          } else
#endif
	    tmpie=CAlloc(sizeof(CAOTImportExport));
	  tmpie->type=IET_REL32_EXPORT;
	  if (tmpex->type & HTT_FUN)
	    tmpie->rip=tmpex(CHashFun *)->exe_addr;
	  else if (tmpex->type & HTT_GLBL_VAR)
	    tmpie->rip=tmpex(CHashGlblVar *)->data_addr_rip;
	  else
	    tmpie->rip=tmpex->val;
	  tmpie->aot=cc->aot;
	  if (tmpex->type & HTF_IMM)
	    tmpie->type++;
#ifdef TARGET_E2K
          // The code buffer is gone by now. Only subtract its two saved
          // addresses; the distance to the next export also includes data.
          if (tmpex->type&HTT_FUN && tmpie->type==IET_REL32_EXPORT && dbg) {
            tmpie->offset=dbg->body[dbg->max_line+1-dbg->min_line]-dbg->body[0];
            if (tmpie->offset>0) {
              if (dbg->e2k_label_bytes)
                tmpie->type=IET_E2K_LABELLED_EXPORT;
              else
                tmpie->type=IET_E2K_TEXT_EXPORT;
            }
          }
#endif
	  tmpie->str=StrNew(tmpex->str);
	  tmpie->src_link=StrNew(tmpex->src_link);
	  QueIns(tmpie,tmpaot->last_ie);
	}
      }
      tmpex=tmpex->next;
    }
  }
}
